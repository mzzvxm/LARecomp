#pragma once

#include <chrono>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "socket_safety.h"

namespace larecomp::online::http {

#if defined(_WIN32)
using Socket = SOCKET;
inline void Close(Socket s) { closesocket(s); }
inline void ShutdownWrite(Socket s) { shutdown(s, SD_SEND); }
inline void ShutdownBoth(Socket s) { shutdown(s, SD_BOTH); }
inline bool Nonblocking(Socket s) { u_long mode = 1; return ioctlsocket(s, FIONBIO, &mode) == 0; }
#else
using Socket = int;
inline void Close(Socket s) { close(s); }
inline void ShutdownWrite(Socket s) { shutdown(s, SHUT_WR); }
inline void ShutdownBoth(Socket s) { shutdown(s, SHUT_RDWR); }
inline bool Nonblocking(Socket s) {
  const int flags = fcntl(s, F_GETFL, 0);
  return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

inline bool NoDelay(Socket s) {
  int enabled = 1;
  return setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&enabled), sizeof(enabled)) == 0;
}

#if defined(_WIN32)
using PollFd = WSAPOLLFD;
inline int PollFds(PollFd* fds, size_t count, int timeout_ms) {
  return WSAPoll(fds, static_cast<ULONG>(count), timeout_ms);
}
#else
using PollFd = pollfd;
inline int PollFds(PollFd* fds, size_t count, int timeout_ms) {
  return ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
}
#endif

inline int LastSocketError() {
#if defined(_WIN32)
  return WSAGetLastError();
#else
  return errno;
#endif
}

inline bool WouldBlockError(int error) {
#if defined(_WIN32)
  return error == WSAEWOULDBLOCK;
#else
  return error == EWOULDBLOCK || error == EAGAIN;
#endif
}

inline bool InterruptedError(int error) {
#if defined(_WIN32)
  (void)error;
  return false;
#else
  return error == EINTR;
#endif
}

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;
inline constexpr std::chrono::milliseconds kStopGrace{2000};

// Keep select's three outcomes distinct. A polling timeout is not a socket error.
inline int WaitReady(Socket s, bool write, Deadline deadline) {
#if !defined(_WIN32)
  if (s < 0 || s >= FD_SETSIZE) return -1;
#endif
  const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now());
  if (remaining.count() <= 0) return 0;
  timeval tv{};
  tv.tv_sec = static_cast<decltype(tv.tv_sec)>(remaining.count() / 1000000);
  tv.tv_usec = static_cast<decltype(tv.tv_usec)>(remaining.count() % 1000000);
  fd_set fds;
  FD_ZERO(&fds);
  FD_SET(s, &fds);
  return select(static_cast<int>(s + 1), write ? nullptr : &fds, write ? &fds : nullptr, nullptr, &tv);
}

inline bool Ready(Socket s, bool write, Deadline deadline) {
  return WaitReady(s, write, deadline) > 0;
}

inline int Receive(Socket s, char* data, int size, Deadline deadline) {
  return Ready(s, false, deadline) ? recv(s, data, size, 0) : -1;
}

inline bool Send(Socket s, const char* data, size_t size, Deadline deadline) {
  const int flags = SendFlags();
  while (size) {
    if (!Ready(s, true, deadline)) return false;
    const int count = static_cast<int>(size > 65536 ? 65536 : size);
    const int n = send(s, data, count, flags);
    if (n <= 0) return false;
    data += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

// The most offered to one send. The rate floor counts what send() takes, and Windows takes a whole offer at
// once however small its send buffer is: with large offers a reader above the floor went a whole window without
// any being taken, and was cut off.
inline constexpr size_t kSendChunkBytes = 4096;

// A transfer may run for a long time as long as it continues making progress.
template <typename Wait = decltype(&WaitReady), typename Write = decltype(&::send)>
inline bool SendProgress(Socket s, const char* data, size_t size, Deadline absolute,
                         std::chrono::milliseconds idle,
                         const std::atomic<bool>* stop = nullptr,
                         size_t min_bytes_per_second = 0,
                         std::chrono::milliseconds rate_grace = std::chrono::milliseconds(0),
                         std::chrono::milliseconds stop_grace = std::chrono::milliseconds(0),
                         Wait wait = WaitReady, Write write = ::send) {
  const int flags = SendFlags();
  const auto started = Clock::now();
  const bool floor_active = min_bytes_per_second != 0;
  bool rate_window_started = !floor_active || rate_grace.count() <= 0;
  auto window_start = started;
  size_t window_sent = 0;
  auto idle_deadline = started + idle;
  bool stop_timing = false;
  Deadline stop_deadline = (Clock::time_point::max)();
  while (size) {
    const auto now = Clock::now();
    if (stop && stop->load()) {
      if (stop_grace.count() <= 0) return false;
      if (!stop_timing) {
        stop_timing = true;
        stop_deadline = now + stop_grace;
      }
      if (now >= stop_deadline) return false;
    }
    const Deadline limit = (std::min)((std::min)(absolute, idle_deadline),
                                      stop_timing ? stop_deadline : (Clock::time_point::max)());
    if (now >= limit) return false;
    if (floor_active) {
      if (!rate_window_started) {
        if (now - started >= rate_grace) {
          rate_window_started = true;
          window_start = now;
          window_sent = 0;
        }
      } else if (now - window_start >= rate_grace) {
        const unsigned long long need =
            (static_cast<unsigned long long>(min_bytes_per_second) *
                 static_cast<unsigned long long>(rate_grace.count()) +
             999ull) /
            1000ull;
        if (window_sent < need) return false;
        window_start = now;
        window_sent = 0;
      }
    }
    const bool watch = stop != nullptr || min_bytes_per_second != 0;
    Deadline slice = watch ? (std::min)(limit, now + std::chrono::milliseconds(100)) : limit;
    if (floor_active && rate_grace.count() > 0)
      slice = (std::min)(slice, window_start + rate_grace);
    // Allow at most one fruitless poll per 5 ms. Count time already spent
    // waiting, and wake sooner for the next deadline or rate check.
    const auto retry_at = (std::min)(slice, now + std::chrono::milliseconds(5));
    const int ready = wait(s, true, slice);
    if (ready < 0) return false;
    if (!ready) {
      std::this_thread::sleep_until(retry_at);
      continue;
    }
    const int count = static_cast<int>(std::min<size_t>(size, kSendChunkBytes));
    const int n = write(s, data, count, flags);
    // Readiness can change before a nonblocking send. Recheck the same
    // deadlines and rate window without crediting any progress.
    if (n < 0 && WouldBlockError(LastSocketError())) {
      std::this_thread::sleep_until(retry_at);
      continue;
    }
    if (n <= 0) return false;
    data += n;
    size -= static_cast<size_t>(n);
    if (rate_window_started) window_sent += static_cast<size_t>(n);
    idle_deadline = Clock::now() + idle;
  }
  return true;
}

inline void Reject(Socket socket) {
  NoSigpipe(socket);
  if (!Nonblocking(socket)) return;
  constexpr char reply[] = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  char discard[4096];
  // Consume only bytes already waiting; the accept loop must never wait for a peer.
  for (int i = 0; i < 4; ++i)
    if (recv(socket, discard, sizeof(discard), 0) <= 0) break;
  const int flags = SendFlags();
  send(socket, reply, sizeof(reply) - 1, flags);
  ShutdownWrite(socket);
}

struct ConnectionCounts {
  std::mutex mutex;
  std::map<uint32_t, size_t> ips;
  size_t total = 0;
};

struct BodyBudget {
  std::mutex mutex;
  size_t used = 0;
  size_t limit = 0;
};

struct ConnectionLease {
  std::shared_ptr<ConnectionCounts> counts;
  uint32_t ip;
  std::string preread;  // request line, headers and any body bytes read ahead
  std::shared_ptr<BodyBudget> budget;
  size_t body_reserved = 0;
  ~ConnectionLease() {
    if (budget && body_reserved) {
      std::lock_guard<std::mutex> budget_lock(budget->mutex);
      budget->used -= body_reserved;
    }
    std::lock_guard<std::mutex> lock(counts->mutex);
    if (--counts->ips[ip] == 0) counts->ips.erase(ip);
    --counts->total;
  }
};

// The limit counts queued and active sockets, including detached downloads.
class Connections {
 public:
  static constexpr size_t kDefaultMaxConnections = 256;
  // Returning true transfers ownership of the socket to the handler.
  using Lease = std::shared_ptr<ConnectionLease>;
  using Handler = std::function<bool(Socket, uint32_t, Deadline, const Lease&)>;
  using RequestBodyLimit = std::function<size_t(const std::string& method, const std::string& path)>;
  explicit Connections(Handler handler, size_t per_ip = 4,
                       std::chrono::milliseconds read_timeout = std::chrono::seconds(10),
                       std::chrono::milliseconds reject_timeout = std::chrono::milliseconds(200),
                       std::chrono::milliseconds queue_timeout = std::chrono::seconds(1),
                       bool preread_headers = false,
                       std::chrono::milliseconds body_idle_timeout = std::chrono::milliseconds(0),
                       std::chrono::milliseconds body_total_timeout = std::chrono::milliseconds(0),
                       size_t max_body_bytes = 1024 * 1024,
                       size_t max_buffered_body_bytes = 64 * 1024 * 1024,
                       RequestBodyLimit request_body_limit = {},
                       size_t max_connections = kDefaultMaxConnections)
      : handler_(std::move(handler)), max_connections_(max_connections), per_ip_(per_ip),
        read_timeout_(read_timeout),
        reject_timeout_(reject_timeout), queue_timeout_(queue_timeout),
        preread_headers_(preread_headers),
        body_idle_timeout_(body_idle_timeout.count() > 0 ? body_idle_timeout : read_timeout),
        body_total_timeout_(body_total_timeout.count() > 0 ? body_total_timeout : read_timeout),
        max_body_bytes_(max_body_bytes),
        max_buffered_body_bytes_(max_buffered_body_bytes),
        request_body_limit_(std::move(request_body_limit)) {
    budget_->limit = max_buffered_body_bytes_;
    for (size_t i = 0; i < kWorkers; ++i) workers_.emplace_back([this] { Work(); });
    for (size_t i = 0; i < 4; ++i) reject_workers_.emplace_back([this] { DrainRejected(); });
    reaper_ = std::thread([this] { Reap(); });
    if (preread_headers_) header_thread_ = std::thread([this] { HeaderLoop(); });
  }
  ~Connections() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    cv_.notify_all();
    {
      std::lock_guard<std::mutex> lock(header_mutex_);
      header_stopping_ = true;
    }
    header_cv_.notify_all();
    if (header_thread_.joinable()) header_thread_.join();
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (!worker_sockets_.empty())
        cv_.wait_until(lock, Clock::now() + kStopGrace,
                       [this] { return worker_sockets_.empty(); });
      for (const Socket socket : worker_sockets_) ShutdownBoth(socket);
    }
    for (auto& worker : workers_) worker.join();
    reaper_.join();
    for (auto& item : queue_) Close(item.socket);
    {
      std::lock_guard<std::mutex> lock(reject_mutex_);
      reject_stopping_ = true;
      for (auto& item : rejected_) Close(item.socket);
      rejected_.clear();
    }
    reject_cv_.notify_all();
    for (auto& worker : reject_workers_) worker.join();
  }
  Connections(const Connections&) = delete;
  Connections& operator=(const Connections&) = delete;

  bool Add(Socket socket, uint32_t ip) {
    std::lock_guard<std::mutex> lock(mutex_);
    NoSigpipe(socket);
#if !defined(_WIN32)
    // Ready() waits with select(), which cannot take this descriptor.
    if (socket < 0 || socket >= FD_SETSIZE) return false;
#endif
    if (stopping_ || !Nonblocking(socket) || !NoDelay(socket)) return false;
    {
      std::lock_guard<std::mutex> counts_lock(counts_->mutex);
      const auto it = counts_->ips.find(ip);
      if (counts_->total >= max_connections_ || (it != counts_->ips.end() && it->second >= per_ip_)) return false;
      ++counts_->ips[ip];
      ++counts_->total;
    }
    Lease lease(new ConnectionLease{counts_, ip, {}, budget_, 0});
    Item item{socket, ip, Clock::now(), std::move(lease)};
    if (preread_headers_) {
      {
        std::lock_guard<std::mutex> header_lock(header_mutex_);
        header_queue_.push_back(std::move(item));
      }
      header_cv_.notify_one();
      return true;
    }
    queue_.push_back(std::move(item));
    cv_.notify_all();
    return true;
  }

  // Send immediately, then let a separate bounded pool drain the peer briefly.
  void Refuse(Socket socket, Lease lease = nullptr) {
    if (!lease) {
      sockaddr_in peer{};
      socklen_t len = sizeof(peer);
      if (getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &len) == 0 &&
          peer.sin_family == AF_INET) {
        std::lock_guard<std::mutex> counts_lock(counts_->mutex);
        ++counts_->ips[peer.sin_addr.s_addr];
        ++counts_->total;
        lease = Lease(new ConnectionLease{counts_, peer.sin_addr.s_addr, {}, nullptr, 0});
      }
    }
    Reject(socket);
    HandToDrain(socket, std::move(lease));
  }

  void HandToDrain(Socket socket, Lease lease = nullptr) {
    bool queued = false;
    {
      std::lock_guard<std::mutex> lock(reject_mutex_);
      if (!reject_stopping_ && rejected_count_ < 32) {
        ++rejected_count_;
        rejected_.push_back({socket, Clock::now() + reject_timeout_, std::move(lease)});
        queued = true;
      }
    }
    if (queued) reject_cv_.notify_one();
    else {
      DrainQueued(socket);
      Close(socket);
    }
  }

 private:
  struct Item { Socket socket; uint32_t ip; Deadline queued; Lease lease; };
  struct Rejected { Socket socket; Deadline deadline; Lease lease; };
  static constexpr size_t kWorkers = 8;
  static constexpr size_t kActivePerIp = 3;

  static void DrainQueued(Socket socket) {
    if (!Nonblocking(socket)) return;
    char discard[4096];
    for (int i = 0; i < 32; ++i)
      if (recv(socket, discard, sizeof(discard), 0) <= 0) break;
  }

  auto Runnable() {
    return std::find_if(queue_.begin(), queue_.end(), [this](const Item& item) {
      const auto it = active_ips_.find(item.ip);
      return it == active_ips_.end() || it->second < kActivePerIp;
    });
  }

  void Reap() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
      if (queue_.empty()) {
        cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        continue;
      }
      const auto expiry = queue_.front().queued + queue_timeout_;
      if (Clock::now() < expiry) {
        cv_.wait_until(lock, expiry);
        continue;
      }
      Item expired = std::move(queue_.front());
      queue_.pop_front();
      lock.unlock();
      Refuse(expired.socket, std::move(expired.lease));
      lock.lock();
    }
  }

  void DrainRejected() {
    for (;;) {
      Rejected item;
      {
        std::unique_lock<std::mutex> lock(reject_mutex_);
        reject_cv_.wait(lock, [this] { return reject_stopping_ || !rejected_.empty(); });
        if (reject_stopping_) return;
        item = rejected_.front();
        rejected_.pop_front();
      }
      char discard[4096];
      while (Ready(item.socket, false, item.deadline))
        if (recv(item.socket, discard, sizeof(discard), 0) <= 0) break;
      Close(item.socket);
      item.lease.reset();
      {
        std::lock_guard<std::mutex> lock(reject_mutex_);
        --rejected_count_;
      }
    }
  }

  void Work() {
    for (;;) {
      Item item;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return stopping_ || Runnable() != queue_.end(); });
        if (stopping_) return;
        const auto next = Runnable();
        item = std::move(*next);
        queue_.erase(next);
        ++active_ips_[item.ip];
        worker_sockets_.insert(item.socket);
      }
      bool transferred = false;
      try { transferred = handler_(item.socket, item.ip, Clock::now() + read_timeout_, item.lease); } catch (...) {}
      {
        std::lock_guard<std::mutex> lock(mutex_);
        worker_sockets_.erase(item.socket);
        if (--active_ips_[item.ip] == 0) active_ips_.erase(item.ip);
      }
      if (!transferred) { ShutdownWrite(item.socket); Close(item.socket); }
      cv_.notify_all();
    }
  }

  static constexpr size_t kMaxHeaderBytes = 16 * 1024;
  struct PendingHeader {
    Item item;
    std::string buffer;
    Deadline deadline;
    Deadline total_deadline = (Clock::time_point::max)();
    size_t body_start = 0;
    size_t body_want = 0;
    bool reading_body = false;
  };

  void SendBadRequest(Socket s, Lease lease = nullptr) {
    constexpr char reply[] =
        "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    Send(s, reply, sizeof(reply) - 1, Clock::now() + std::chrono::milliseconds(500));
    ShutdownWrite(s);
    HandToDrain(s, std::move(lease));
  }

  void SendPayloadTooLarge(Socket s, Lease lease = nullptr) {
    constexpr char reply[] =
        "HTTP/1.1 413 Payload Too Large\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    Send(s, reply, sizeof(reply) - 1, Clock::now() + std::chrono::milliseconds(500));
    ShutdownWrite(s);
    HandToDrain(s, std::move(lease));
  }

  void SendServiceUnavailable(Socket s, Lease lease = nullptr) {
    constexpr char reply[] =
        "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    Send(s, reply, sizeof(reply) - 1, Clock::now() + std::chrono::milliseconds(500));
    ShutdownWrite(s);
    HandToDrain(s, std::move(lease));
  }

  bool ReserveBody(const Lease& lease, size_t bytes) {
    if (!lease || !lease->budget || bytes == 0) return true;
    std::lock_guard<std::mutex> lock(lease->budget->mutex);
    if (bytes > lease->budget->limit || lease->budget->used > lease->budget->limit - bytes)
      return false;
    lease->budget->used += bytes;
    lease->body_reserved += bytes;
    return true;
  }

  static bool ParseContentLength(const std::string& head, size_t max_body, size_t* want,
                                 bool* has_length) {
    std::string lower;
    lower.reserve(head.size());
    for (const char c : head)
      lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    const size_t at = lower.find("\r\ncontent-length:");
    *has_length = at != std::string::npos;
    *want = 0;
    if (!*has_length) return true;
    const unsigned long long parsed = std::strtoull(lower.c_str() + at + 17, nullptr, 10);
    if (parsed > max_body) return false;
    *want = static_cast<size_t>(parsed);
    return true;
  }

  static void ParseRequestLine(const std::string& head, std::string* method, std::string* path) {
    const size_t line_end = head.find("\r\n");
    const size_t first = head.find(' ');
    if (first == std::string::npos || (line_end != std::string::npos && first > line_end)) return;
    const size_t second = head.find(' ', first + 1);
    if (second == std::string::npos || second <= first + 1 ||
        (line_end != std::string::npos && second > line_end)) {
      return;
    }
    *method = head.substr(0, first);
    *path = head.substr(first + 1, second - first - 1);
    const size_t query = path->find('?');
    if (query != std::string::npos) path->resize(query);
  }

  size_t BodyLimitFor(const std::string& head) const {
    if (!request_body_limit_) return max_body_bytes_;
    std::string method, path;
    ParseRequestLine(head, &method, &path);
    if (method.empty() || path.empty()) return max_body_bytes_;
    const size_t route_limit = request_body_limit_(method, path);
    return route_limit < max_body_bytes_ ? route_limit : max_body_bytes_;
  }

  void FinishHeader(Item item) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (!stopping_) {
        queue_.push_back(std::move(item));
        cv_.notify_all();
        return;
      }
    }
    Close(item.socket);
  }

  void HeaderLoop() {
    std::vector<PendingHeader> active;
    for (;;) {
      {
        std::unique_lock<std::mutex> lock(header_mutex_);
        if (active.empty() && header_queue_.empty() && !header_stopping_)
          header_cv_.wait(lock, [this] { return header_stopping_ || !header_queue_.empty(); });
        if (header_stopping_) break;
        while (!header_queue_.empty()) {
          PendingHeader pending;
          pending.deadline = Clock::now() + read_timeout_;
          pending.item = std::move(header_queue_.front());
          header_queue_.pop_front();
          active.push_back(std::move(pending));
        }
      }
      if (active.empty()) continue;
      auto now = Clock::now();
      for (size_t i = 0; i < active.size();) {
        if (now >= active[i].deadline) {
          Item failed = std::move(active[i].item);
          active.erase(active.begin() + static_cast<std::ptrdiff_t>(i));
          SendBadRequest(failed.socket, std::move(failed.lease));
          continue;
        }
        ++i;
      }
      if (active.empty()) continue;
      Deadline next_deadline = active.front().deadline;
      for (const auto& pending : active)
        if (pending.deadline < next_deadline) next_deadline = pending.deadline;
      now = Clock::now();
      auto wait_ms = std::chrono::duration_cast<std::chrono::milliseconds>(next_deadline - now).count();
      if (wait_ms > 50) wait_ms = 50;
      if (wait_ms < 0) wait_ms = 0;
      std::vector<PollFd> fds(active.size());
      for (size_t i = 0; i < active.size(); ++i) {
        fds[i].fd = active[i].item.socket;
        fds[i].events = POLLIN;
        fds[i].revents = 0;
      }
      const int ready = PollFds(fds.data(), fds.size(), static_cast<int>(wait_ms));
      if (ready < 0) {
        if (!InterruptedError(LastSocketError()))
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        continue;
      }
      if (ready == 0) continue;
      for (size_t i = 0; i < active.size();) {
        if ((fds[i].revents & (POLLIN | POLLERR | POLLHUP)) == 0) {
          ++i;
          continue;
        }
        bool failed = false;
        bool too_large = false;
        bool budget_refused = false;
        bool complete = false;
        char chunk[8192];
        if (active[i].reading_body) {
          for (;;) {
            const int n = recv(active[i].item.socket, chunk, sizeof(chunk), 0);
            if (n > 0) {
              active[i].buffer.append(chunk, static_cast<size_t>(n));
              if (active[i].buffer.size() - active[i].body_start >= active[i].body_want) {
                complete = true;
                break;
              }
              const auto now = Clock::now();
              const Deadline idle = now + body_idle_timeout_;
              active[i].deadline = (std::min)(idle, active[i].total_deadline);
            } else if (n == 0) {
              failed = true;
              break;
            } else {
              const int error = LastSocketError();
              if (InterruptedError(error)) continue;
              if (WouldBlockError(error)) break;
              failed = true;
              break;
            }
          }
        } else {
          for (;;) {
            const int n = recv(active[i].item.socket, chunk, sizeof(chunk), 0);
            if (n > 0) {
              active[i].buffer.append(chunk, static_cast<size_t>(n));
              const size_t header_end = active[i].buffer.find("\r\n\r\n");
              if (header_end != std::string::npos) {
                if (header_end + 4 > kMaxHeaderBytes) {
                  failed = true;
                  break;
                }
                size_t want = 0;
                bool has_length = false;
                const std::string head = active[i].buffer.substr(0, header_end);
                if (!ParseContentLength(head, BodyLimitFor(head), &want,
                                        &has_length)) {
                  too_large = true;
                  break;
                }
                if (has_length && want > 0 && !ReserveBody(active[i].item.lease, want)) {
                  budget_refused = true;
                  break;
                }
                const size_t body_start = header_end + 4;
                if (!has_length) {
                  if (active[i].buffer.size() != body_start) failed = true;
                  else complete = true;
                  break;
                }
                if (active[i].buffer.size() - body_start >= want) {
                  complete = true;
                  break;
                }
                active[i].reading_body = true;
                active[i].body_start = body_start;
                active[i].body_want = want;
                const auto now = Clock::now();
                active[i].total_deadline = now + body_total_timeout_;
                active[i].deadline = (std::min)(now + body_idle_timeout_, active[i].total_deadline);
                break;
              }
              if (active[i].buffer.size() > kMaxHeaderBytes) {
                failed = true;
                break;
              }
            } else if (n == 0) {
              failed = true;
              break;
            } else {
              const int error = LastSocketError();
              if (InterruptedError(error)) continue;
              if (WouldBlockError(error)) break;
              failed = true;
              break;
            }
          }
        }
        if (budget_refused) {
          Item item = std::move(active[i].item);
          active.erase(active.begin() + static_cast<std::ptrdiff_t>(i));
          fds.erase(fds.begin() + static_cast<std::ptrdiff_t>(i));
          SendServiceUnavailable(item.socket, std::move(item.lease));
          continue;
        }
        if (too_large) {
          Item item = std::move(active[i].item);
          active.erase(active.begin() + static_cast<std::ptrdiff_t>(i));
          fds.erase(fds.begin() + static_cast<std::ptrdiff_t>(i));
          SendPayloadTooLarge(item.socket, std::move(item.lease));
          continue;
        }
        if (failed) {
          Item item = std::move(active[i].item);
          active.erase(active.begin() + static_cast<std::ptrdiff_t>(i));
          fds.erase(fds.begin() + static_cast<std::ptrdiff_t>(i));
          SendBadRequest(item.socket, std::move(item.lease));
          continue;
        }
        if (complete) {
          Item item = std::move(active[i].item);
          item.lease->preread = std::move(active[i].buffer);
          item.queued = Clock::now();
          active.erase(active.begin() + static_cast<std::ptrdiff_t>(i));
          fds.erase(fds.begin() + static_cast<std::ptrdiff_t>(i));
          FinishHeader(std::move(item));
          continue;
        }
        ++i;
      }
    }
    for (auto& pending : active) {
      Close(pending.item.socket);
      pending.item.lease.reset();
    }
    {
      std::lock_guard<std::mutex> lock(header_mutex_);
      for (auto& item : header_queue_) Close(item.socket);
      header_queue_.clear();
    }
  }

  Handler handler_;
  size_t max_connections_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Item> queue_;
  std::map<uint32_t, size_t> active_ips_;
  std::set<Socket> worker_sockets_;
  std::mutex reject_mutex_;
  std::condition_variable reject_cv_;
  std::deque<Rejected> rejected_;
  std::vector<std::thread> reject_workers_;
  size_t rejected_count_ = 0;
  bool reject_stopping_ = false;
  std::shared_ptr<ConnectionCounts> counts_ = std::make_shared<ConnectionCounts>();
  std::vector<std::thread> workers_;
  std::thread reaper_;
  size_t per_ip_;
  std::chrono::milliseconds read_timeout_;
  std::chrono::milliseconds reject_timeout_;
  std::chrono::milliseconds queue_timeout_;
  bool preread_headers_ = false;
  std::chrono::milliseconds body_idle_timeout_;
  std::chrono::milliseconds body_total_timeout_;
  size_t max_body_bytes_ = 1024 * 1024;
  size_t max_buffered_body_bytes_ = 64 * 1024 * 1024;
  RequestBodyLimit request_body_limit_;
  std::shared_ptr<BodyBudget> budget_ = std::make_shared<BodyBudget>();
  std::mutex header_mutex_;
  std::condition_variable header_cv_;
  std::deque<Item> header_queue_;
  std::thread header_thread_;
  bool header_stopping_ = false;
  bool stopping_ = false;
};

}  // namespace larecomp::online::http

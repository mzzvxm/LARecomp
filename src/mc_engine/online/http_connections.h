#pragma once

#include <chrono>
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#else
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace larecomp::online::http {

#if defined(_WIN32)
using Socket = SOCKET;
inline void Close(Socket s) { closesocket(s); }
inline bool Nonblocking(Socket s) { u_long mode = 1; return ioctlsocket(s, FIONBIO, &mode) == 0; }
#else
using Socket = int;
inline void Close(Socket s) { close(s); }
inline bool Nonblocking(Socket s) {
  const int flags = fcntl(s, F_GETFL, 0);
  return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;

inline bool Ready(Socket s, bool write, Deadline deadline) {
#if !defined(_WIN32)
  if (s < 0 || s >= FD_SETSIZE) return false;
#endif
  const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now());
  if (remaining.count() <= 0) return false;
  timeval tv{static_cast<long>(remaining.count() / 1000000),
             static_cast<long>(remaining.count() % 1000000)};
  fd_set fds;
  FD_ZERO(&fds);
  FD_SET(s, &fds);
  return select(static_cast<int>(s + 1), write ? nullptr : &fds, write ? &fds : nullptr, nullptr, &tv) > 0;
}

inline int Receive(Socket s, char* data, int size, Deadline deadline) {
  return Ready(s, false, deadline) ? recv(s, data, size, 0) : -1;
}

inline bool Send(Socket s, const char* data, size_t size, Deadline deadline) {
#ifdef MSG_NOSIGNAL
  constexpr int flags = MSG_NOSIGNAL;
#else
  constexpr int flags = 0;
#endif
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

// A transfer may run for a long time as long as it continues making progress.
inline bool SendProgress(Socket s, const char* data, size_t size, Deadline absolute,
                         std::chrono::milliseconds idle) {
#ifdef MSG_NOSIGNAL
  constexpr int flags = MSG_NOSIGNAL;
#else
  constexpr int flags = 0;
#endif
  auto idle_deadline = Clock::now() + idle;
  while (size) {
    if (!Ready(s, true, (std::min)(absolute, idle_deadline))) return false;
    const int count = static_cast<int>(std::min<size_t>(size, 65536));
    const int n = send(s, data, count, flags);
    if (n <= 0) return false;
    data += n;
    size -= static_cast<size_t>(n);
    idle_deadline = Clock::now() + idle;
  }
  return true;
}

// The limit counts queued and active sockets, including slow downloads.
class Connections {
 public:
  // Returning true transfers ownership of the socket to the handler.
  using Handler = std::function<bool(Socket, uint32_t, Deadline)>;
  explicit Connections(Handler handler) : handler_(std::move(handler)) {
    for (size_t i = 0; i < kWorkers; ++i) workers_.emplace_back([this] { Work(); });
  }
  ~Connections() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    cv_.notify_all();
    for (auto& worker : workers_) worker.join();
  }
  Connections(const Connections&) = delete;
  Connections& operator=(const Connections&) = delete;

  bool Add(Socket socket, uint32_t ip) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || total_ == kMaxConnections || counts_[ip] >= kPerIp || !Nonblocking(socket)) {
      if (counts_[ip] == 0) counts_.erase(ip);
      return false;
    }
    ++counts_[ip];
    ++total_;
    queue_.push_back({socket, ip, Clock::now() + std::chrono::seconds(10)});
    cv_.notify_one();
    return true;
  }

 private:
  struct Item { Socket socket; uint32_t ip; Deadline deadline; };
  static constexpr size_t kWorkers = 8;
  static constexpr size_t kMaxConnections = 32;
  static constexpr size_t kPerIp = 4;

  void Work() {
    for (;;) {
      Item item;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        if (queue_.empty()) return;
        item = queue_.front();
        queue_.pop_front();
      }
      bool transferred = false;
      try { transferred = handler_(item.socket, item.ip, item.deadline); } catch (...) {}
      if (!transferred) Close(item.socket);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (--counts_[item.ip] == 0) counts_.erase(item.ip);
        --total_;
      }
    }
  }
  Handler handler_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Item> queue_;
  std::map<uint32_t, size_t> counts_;
  std::vector<std::thread> workers_;
  size_t total_ = 0;
  bool stopping_ = false;
};

}  // namespace larecomp::online::http

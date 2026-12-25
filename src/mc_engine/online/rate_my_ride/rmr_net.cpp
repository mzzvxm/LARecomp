#include "rmr_net.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>

#include "rmr_protocol.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "../http_connections.h"
#include "../socket_safety.h"
#include "../socket_activation.h"

#include "../server_alias_lookup.h"

namespace rmr::net {

namespace {

#if defined(_WIN32)
using socket_t = SOCKET;
constexpr socket_t kBadSocket = INVALID_SOCKET;
void CloseSocket(socket_t s) { closesocket(s); }
int LastError() { return WSAGetLastError(); }
bool WouldBlock(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
#else
using socket_t = int;
constexpr socket_t kBadSocket = -1;
void CloseSocket(socket_t s) { close(s); }
int LastError() { return errno; }
bool WouldBlock(int e) { return e == EINPROGRESS || e == EWOULDBLOCK || e == EAGAIN; }
#endif

constexpr size_t kMaxHeaderBytes = 16 * 1024;

bool EnsureStartup() {
#if defined(_WIN32)
  static std::once_flag once;
  static bool ok = false;
  std::call_once(once, [] {
    WSADATA wsa;
    ok = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
  });
  return ok;
#else
  return true;
#endif
}

void SetBlocking(socket_t s, bool blocking) {
#if defined(_WIN32)
  u_long mode = blocking ? 0 : 1;
  ioctlsocket(s, FIONBIO, &mode);
#else
  int flags = fcntl(s, F_GETFL, 0);
  fcntl(s, F_SETFL, blocking ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK));
#endif
}

void SetIoTimeouts(socket_t s, int ms) {
#if defined(_WIN32)
  DWORD t = static_cast<DWORD>(ms);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
#else
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
  int one = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
}

bool SendAll(socket_t s, const uint8_t* data, size_t size) {
  while (size > 0) {
    const int chunk = static_cast<int>(std::min<size_t>(size, 64 * 1024));
    const int n = send(s, reinterpret_cast<const char*>(data), chunk, larecomp::online::SendFlags());
    if (n <= 0) return false;
    data += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

void ParseHeaders(const std::string& head,
                  std::vector<std::pair<std::string, std::string>>* out) {
  size_t pos = head.find("\r\n");
  if (pos == std::string::npos) return;
  pos += 2;
  while (pos < head.size()) {
    size_t end = head.find("\r\n", pos);
    if (end == std::string::npos) end = head.size();
    const std::string line = head.substr(pos, end - pos);
    pos = end + 2;
    const size_t colon = line.find(':');
    if (colon == std::string::npos || colon == 0) continue;
    std::string name = line.substr(0, colon);
    std::string value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
      value.erase(0, 1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
      value.pop_back();
    out->emplace_back(std::move(name), std::move(value));
  }
}

// Reads one HTTP message (request or response) into `head` (start line +
// headers, without the blank line) and `body`. `max_body` bounds the
// Content-Length the peer may announce. Without Content-Length (responses
// only), reads until the peer closes.
bool ReadMessage(socket_t s, std::string& head, std::vector<uint8_t>& body, size_t max_body,
                 bool allow_until_close, bool& timed_out,
                 const larecomp::online::http::Deadline* deadline = nullptr,
                 int body_idle_ms = 0, int body_total_ms = 0,
                 const std::string* preread = nullptr) {
  namespace http = larecomp::online::http;
  std::string buf;
  size_t header_end = std::string::npos;
  char chunk[8192];
  timed_out = false;
  if (preread) {
    buf = *preread;
    header_end = buf.find("\r\n\r\n");
    if (header_end == std::string::npos || header_end + 4 > kMaxHeaderBytes) return false;
  }
  while (header_end == std::string::npos) {
    const int n = deadline ? http::Receive(s, chunk, sizeof(chunk), *deadline)
                           : recv(s, chunk, sizeof(chunk), 0);
    if (n <= 0) {
      timed_out = n < 0;
      return false;
    }
    buf.append(chunk, static_cast<size_t>(n));
    header_end = buf.find("\r\n\r\n");
    if ((header_end == std::string::npos && buf.size() > kMaxHeaderBytes) ||
        (header_end != std::string::npos && header_end + 4 > kMaxHeaderBytes)) return false;
  }
  head = buf.substr(0, header_end);
  body.assign(buf.begin() + static_cast<std::ptrdiff_t>(header_end + 4), buf.end());

  const std::string lower = Lower(head);
  const http::Deadline body_total_deadline =
      deadline && body_total_ms > 0 ? http::Clock::now() + std::chrono::milliseconds(body_total_ms)
                                    : http::Clock::time_point::max();
  auto body_receive = [&](char* out, int size) -> int {
    if (!deadline) return recv(s, out, size, 0);
    if (body_idle_ms <= 0) return http::Receive(s, out, size, *deadline);
    const auto idle_deadline = http::Clock::now() + std::chrono::milliseconds(body_idle_ms);
    return http::Receive(s, out, size, std::min(idle_deadline, body_total_deadline));
  };
  const size_t cl = lower.find("\r\ncontent-length:");
  if (cl == std::string::npos) {
    if (!allow_until_close) return body.empty();
    for (;;) {
      const int n = body_receive(chunk, sizeof(chunk));
      if (n == 0) return true;
      if (n < 0) {
        timed_out = true;
        return false;
      }
      body.insert(body.end(), chunk, chunk + n);
      if (body.size() > max_body) return false;
    }
  }
  const unsigned long long want = std::strtoull(lower.c_str() + cl + 17, nullptr, 10);
  if (want > max_body) return false;
  while (body.size() < want) {
    const int n = body_receive(chunk, sizeof(chunk));
    if (n <= 0) {
      timed_out = n < 0;
      return false;
    }
    body.insert(body.end(), chunk, chunk + n);
  }
  body.resize(static_cast<size_t>(want));
  return true;
}

const char* StatusText(int status) {
  switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    default: return "Internal Server Error";
  }
}

}  // namespace

size_t DefaultRouteBodyLimit(const std::string& method, const std::string& path) {
  if (path == "/identity/v1" && method == "POST") return kMasterIdentityBodyBytes;
  if (path == "/servers") return kSmallRouteBodyBytes;
  if (path == "/rmr/v1" && method == "POST") return kMaxServerRequestBytes;
  if (path == "/lb/v1" && method == "POST") return kLeaderboardBodyBytes;
  if (path == "/decals/v1" && method == "POST") return kDecalBodyBytes;
  if (path == "/identity/v1" || path == "/rmr/v1" || path == "/lb/v1" || path == "/decals/v1")
    return kSmallRouteBodyBytes;
  return std::numeric_limits<size_t>::max();
}

void SplitHostPort(const std::string& in, std::string& host, uint16_t& port) {
  host = in;
  while (!host.empty() && std::isspace(static_cast<unsigned char>(host.back()))) host.pop_back();
  while (!host.empty() && std::isspace(static_cast<unsigned char>(host.front()))) host.erase(0, 1);
  if (host.rfind("http://", 0) == 0) host = host.substr(7);
  const size_t slash = host.find('/');
  if (slash != std::string::npos) host.resize(slash);
  const size_t colon = host.rfind(':');
  if (colon != std::string::npos) {
    const int p = std::atoi(host.c_str() + colon + 1);
    if (p > 0 && p < 65536) port = static_cast<uint16_t>(p);
    host.resize(colon);
  }
}

PostResult Post(const std::string& host, uint16_t port, const std::string& path,
                const std::vector<uint8_t>& body, int connect_timeout_ms, int io_timeout_ms) {
  PostResult res;
  if (!EnsureStartup()) {
    res.error = "socket startup failed";
    return res;
  }

  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  addrinfo* ai = nullptr;
  const std::string port_str = std::to_string(port);
  if (getaddrinfo(larecomp::server_alias::ConnectHost(host).c_str(), port_str.c_str(), &hints, &ai) != 0 || !ai) {
    res.error = "cannot resolve '" + host + "'";
    return res;
  }

  socket_t s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
  if (s == kBadSocket) {
    freeaddrinfo(ai);
    res.error = "socket() failed";
    return res;
  }
  larecomp::online::NoSigpipe(s);

  // Non-blocking connect so an unreachable server costs connect_timeout_ms,
  // not the OS default of ~20 s.
  SetBlocking(s, false);
  int rc = connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
  freeaddrinfo(ai);
  if (rc != 0) {
    if (!WouldBlock(LastError())) {
      CloseSocket(s);
      res.error = "connect failed (" + std::to_string(LastError()) + ")";
      return res;
    }
    fd_set wr, ex;
    FD_ZERO(&wr);
    FD_ZERO(&ex);
    FD_SET(s, &wr);
    FD_SET(s, &ex);
    timeval tv{connect_timeout_ms / 1000, (connect_timeout_ms % 1000) * 1000};
    rc = select(static_cast<int>(s + 1), nullptr, &wr, &ex, &tv);
    int so_error = 0;
    socklen_t len = sizeof(so_error);
    getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_error), &len);
    if (rc <= 0 || so_error != 0 || !FD_ISSET(s, &wr)) {
      CloseSocket(s);
      res.timed_out = rc == 0;
      res.error = rc == 0 ? "connect timed out" : "connection refused";
      return res;
    }
  }
  SetBlocking(s, true);
  SetIoTimeouts(s, io_timeout_ms);

  std::string head = "POST " + path + " HTTP/1.1\r\nHost: " + host + ":" + port_str +
                     "\r\nUser-Agent: larecomp-rmr\r\nContent-Type: application/octet-stream"
                     "\r\nContent-Length: " + std::to_string(body.size()) +
                     "\r\nConnection: close\r\n\r\n";
  if (!SendAll(s, reinterpret_cast<const uint8_t*>(head.data()), head.size()) ||
      !SendAll(s, body.data(), body.size())) {
    CloseSocket(s);
    res.error = "send failed";
    return res;
  }
  res.sent = true;

  std::string resp_head;
  bool timed_out = false;
  const bool ok = ReadMessage(s, resp_head, res.body, kMaxRequestBytes, true, timed_out);
  CloseSocket(s);
  if (!ok) {
    res.timed_out = timed_out;
    res.error = timed_out ? "response timed out" : "bad or truncated response";
    return res;
  }
  // "HTTP/1.1 200 OK"
  const size_t sp = resp_head.find(' ');
  res.status = sp == std::string::npos ? 0 : std::atoi(resp_head.c_str() + sp + 1);
  res.transport_ok = res.status > 0;
  if (!res.transport_ok) res.error = "not an HTTP response";
  return res;
}

namespace {

constexpr size_t kLargeSendWorkers = 2;
constexpr size_t kLargeResponseBytes = 64 * 1024;
constexpr size_t kMinResponseRate = 16 * 1024;
constexpr auto kResponseRateGrace = std::chrono::milliseconds(3000);
constexpr auto kResponseDeadline = std::chrono::milliseconds(10000);
constexpr auto kResponseIdle = std::chrono::milliseconds(10000);
// Windows takes the send() pieces no faster for a small buffer, and lets a far player have only this much on
// its way per round trip. Elsewhere send() takes what fits, so a larger one would count in large steps.
#ifdef _WIN32
constexpr int kServerSendBufferBytes = 64 * 1024;
#else
constexpr int kServerSendBufferBytes = 16 * 1024;
#endif
constexpr auto kLargeSendQueueWait = std::chrono::milliseconds(2000);

larecomp::online::http::Deadline ResponseDeadline(
    larecomp::online::http::Clock::time_point start, size_t bytes) {
  const unsigned long long rate_ms =
      (static_cast<unsigned long long>(bytes) * 1000ull + kMinResponseRate - 1) / kMinResponseRate;
  const auto budget = (std::max)(kResponseDeadline,
                                 std::chrono::milliseconds(rate_ms + kResponseRateGrace.count()));
  return start + budget;
}

void SendBusyResponse(socket_t socket) {
  constexpr char reply[] =
      "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  larecomp::online::http::Send(socket, reply, sizeof(reply) - 1,
                               larecomp::online::http::Clock::now() +
                                   std::chrono::milliseconds(500));
  larecomp::online::http::ShutdownWrite(socket);
  CloseSocket(socket);
}

bool ServeListener(socket_t ls, const Handler& handler, const std::atomic<bool>& stop,
                   size_t per_ip, int read_timeout_ms, size_t max_body_bytes,
                   size_t body_budget_bytes, const RouteBodyLimit& route_body_limit,
                   size_t max_connections) {
  namespace http = larecomp::online::http;
  struct SendJob {
    socket_t socket = kBadSocket;
    uint32_t ip = 0;
    http::Connections::Lease lease;
    std::string head;
    std::vector<uint8_t> body;
    http::Deadline enqueued;
    http::Deadline deadline;
  };
  class LargeSendPool {
   public:
    explicit LargeSendPool(const std::atomic<bool>& stop) : stop_(stop) {
      for (size_t i = 0; i < kLargeSendWorkers; ++i) workers_.emplace_back([this] { Work(); });
      expiry_ = std::thread([this] { Expire(); });
    }
    ~LargeSendPool() {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
      }
      cv_.notify_all();
      if (expiry_.joinable()) expiry_.join();
      for (auto& worker : workers_) worker.join();
    }
    LargeSendPool(const LargeSendPool&) = delete;
    LargeSendPool& operator=(const LargeSendPool&) = delete;
    bool Submit(SendJob job) {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return false;
        job.enqueued = http::Clock::now();
        queue_.push_back(std::move(job));
      }
      cv_.notify_all();
      return true;
    }

   private:
    void Expire() {
      for (;;) {
        SendJob job;
        {
          std::unique_lock<std::mutex> lock(mutex_);
          for (;;) {
            if (stopping_) return;
            const auto now = http::Clock::now();
            auto expired = std::find_if(queue_.begin(), queue_.end(), [&](const SendJob& queued) {
              return now - queued.enqueued >= kLargeSendQueueWait;
            });
            if (expired != queue_.end()) {
              job = std::move(*expired);
              queue_.erase(expired);
              break;
            }
            auto next = now + std::chrono::milliseconds(100);
            for (const auto& queued : queue_) {
              const auto due = queued.enqueued + kLargeSendQueueWait;
              if (due < next) next = due;
            }
            cv_.wait_until(lock, next);
          }
        }
        SendBusyResponse(job.socket);
        cv_.notify_all();
      }
    }

    void Work() {
      for (;;) {
        SendJob job;
        bool stopping = false;
        {
          std::unique_lock<std::mutex> lock(mutex_);
          for (;;) {
            if (stopping_) {
              if (queue_.empty()) return;
              job = std::move(queue_.front());
              queue_.pop_front();
              stopping = true;
              break;
            }
            const auto now = http::Clock::now();
            auto eligible = std::find_if(queue_.begin(), queue_.end(), [&](const SendJob& queued) {
              return now - queued.enqueued < kLargeSendQueueWait && active_ips_[queued.ip] == 0;
            });
            if (eligible != queue_.end()) {
              job = std::move(*eligible);
              queue_.erase(eligible);
              ++active_ips_[job.ip];
              break;
            }
            cv_.wait(lock);
          }
        }
        if (stopping) {
          CloseSocket(job.socket);
          continue;
        }
        const auto send_start = http::Clock::now();
        job.deadline = ResponseDeadline(send_start, job.head.size() + job.body.size());
        bool ok = http::SendProgress(job.socket, job.head.data(), job.head.size(), job.deadline,
                                     kResponseIdle, &stop_, kMinResponseRate,
                                     kResponseRateGrace, http::kStopGrace);
        if (ok && !job.body.empty())
          ok = http::SendProgress(job.socket, reinterpret_cast<const char*>(job.body.data()),
                                  job.body.size(), job.deadline, kResponseIdle, &stop_,
                                  kMinResponseRate, kResponseRateGrace, http::kStopGrace);
        (void)ok;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          const auto it = active_ips_.find(job.ip);
          if (it != active_ips_.end() && --it->second == 0) active_ips_.erase(it);
        }
        cv_.notify_all();
        CloseSocket(job.socket);
      }
    }
    const std::atomic<bool>& stop_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<SendJob> queue_;
    std::map<uint32_t, size_t> active_ips_;
    std::vector<std::thread> workers_;
    std::thread expiry_;
    bool stopping_ = false;
  };
  LargeSendPool large_sends(stop);
  http::Connections connections([&](socket_t cs, uint32_t ip, http::Deadline deadline,
                                    const http::Connections::Lease& lease) {
    sockaddr_in peer{};
    socklen_t plen = sizeof(peer);
    if (getpeername(cs, reinterpret_cast<sockaddr*>(&peer), &plen) != 0) return false;
    HttpRequest req;
    char ip_text[64] = {};
    inet_ntop(AF_INET, &peer.sin_addr, ip_text, sizeof(ip_text));
    req.peer = std::string(ip_text) + ":" + std::to_string(ntohs(peer.sin_port));

    HttpResponse resp;
    std::string head;
    bool timed_out = false;
    const std::string* preread = lease ? &lease->preread : nullptr;
    if (!ReadMessage(cs, head, req.body, kMaxRequestBytes, false, timed_out, &deadline,
                     kServerBodyIdleTimeoutMs, kServerBodyTotalTimeoutMs, preread)) {
      resp.status = 400;
    } else {
      const size_t a = head.find(' ');
      const size_t b = a == std::string::npos ? a : head.find(' ', a + 1);
      if (a == std::string::npos || b == std::string::npos) {
        resp.status = 400;
      } else {
        req.method = head.substr(0, a);
        req.path = head.substr(a + 1, b - a - 1);
        ParseHeaders(head, &req.headers);
        handler(req, resp);
      }
    }
    std::string out = "HTTP/1.1 " + std::to_string(resp.status) + " " + StatusText(resp.status) +
                      "\r\nContent-Type: " + resp.content_type +
                      "\r\nContent-Length: " + std::to_string(resp.body.size()) +
                      "\r\nConnection: close\r\n\r\n";
    if (out.size() + resp.body.size() > kLargeResponseBytes) {
      if (!large_sends.Submit(SendJob{cs, ip, lease, std::move(out), std::move(resp.body), {}, {}}))
        CloseSocket(cs);
      return true;
    }
    const auto write_deadline = ResponseDeadline(http::Clock::now(), out.size() + resp.body.size());
    if (http::SendProgress(cs, out.data(), out.size(), write_deadline, kResponseIdle, &stop,
                           kMinResponseRate, kResponseRateGrace, http::kStopGrace))
      http::SendProgress(cs, reinterpret_cast<const char*>(resp.body.data()), resp.body.size(),
                         write_deadline, kResponseIdle, &stop, kMinResponseRate, kResponseRateGrace,
                         http::kStopGrace);
    return false;
  }, per_ip, std::chrono::milliseconds(read_timeout_ms), std::chrono::milliseconds(200),
     std::chrono::seconds(1), true,
     std::chrono::milliseconds(kServerBodyIdleTimeoutMs),
     std::chrono::milliseconds(kServerBodyTotalTimeoutMs), max_body_bytes, body_budget_bytes,
     route_body_limit, max_connections);
  while (!stop.load()) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(ls, &rd);
    timeval tv{1, 0};
    if (select(static_cast<int>(ls + 1), &rd, nullptr, nullptr, &tv) <= 0) continue;

    sockaddr_in peer{};
    socklen_t plen = sizeof(peer);
    socket_t cs = accept(ls, reinterpret_cast<sockaddr*>(&peer), &plen);
    if (cs == kBadSocket) continue;
    larecomp::online::NoSigpipe(cs);
    int send_buffer = kServerSendBufferBytes;
    setsockopt(cs, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&send_buffer),
               sizeof(send_buffer));
    if (!connections.Add(cs, peer.sin_addr.s_addr)) connections.Refuse(cs);
  }
  CloseSocket(ls);
  return true;
}

}  // namespace

bool Serve(uint16_t port, const Handler& handler, const std::atomic<bool>& stop,
           std::string* error, uint32_t bind_ipv4, size_t per_ip, int read_timeout_ms,
           size_t max_body_bytes, size_t body_budget_bytes, RouteBodyLimit route_body_limit,
           size_t max_connections) {
  if (!EnsureStartup()) {
    if (error) *error = "socket startup failed";
    return false;
  }
  socket_t ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (ls == kBadSocket) {
    if (error) *error = "socket() failed";
    return false;
  }
  larecomp::online::NoSigpipe(ls);
#if !defined(_WIN32)
  int one = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(bind_ipv4);
  if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(ls, kServerListenBacklog) != 0) {
    const int socket_error = LastError();
    char ip[64] = {};
    inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));
    if (error) *error = "cannot listen on TCP " + std::string(ip) + ":" + std::to_string(port) + " (" +
                        std::to_string(socket_error) + ")";
    CloseSocket(ls);
    return false;
  }
  return ServeListener(ls, handler, stop, per_ip, read_timeout_ms, max_body_bytes,
                       body_budget_bytes, route_body_limit, max_connections);
}

bool ServeOnSocket(std::intptr_t listener, const Handler& handler,
                   const std::atomic<bool>& stop, std::string* error,
                   size_t per_ip, int read_timeout_ms, size_t max_body_bytes,
                   size_t body_budget_bytes, RouteBodyLimit route_body_limit,
                   size_t max_connections) {
  if (!EnsureStartup()) {
    if (error) *error = "socket startup failed";
    return false;
  }
  const socket_t ls = static_cast<socket_t>(listener);
  larecomp::online::NoSigpipe(ls);
  if (!larecomp::online::ActivatedSocketIsIpv4(ls)) {
    if (error) *error = "passed listener is not an IPv4 socket";
    CloseSocket(ls);
    return false;
  }
  if (!larecomp::online::ActivatedSocketIsListeningTcp(ls)) {
    if (error) *error = "passed listener is not a listening TCP stream socket";
    CloseSocket(ls);
    return false;
  }
  return ServeListener(ls, handler, stop, per_ip, read_timeout_ms, max_body_bytes,
                       body_budget_bytes, route_body_limit, max_connections);
}

}  // namespace rmr::net

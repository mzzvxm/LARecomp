// Standalone, from this folder: clang++ -std=c++20 -pthread http_server_test.cpp
// rate_my_ride/rmr_net.cpp rate_my_ride/rmr_protocol.cpp -o http_server_test
// On Windows link ws2_32 instead of -pthread.
#include "rate_my_ride/rmr_net.h"
#include "rate_my_ride/execute_rule.h"
#include "http_connections.h"
#include "test_host_env.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
constexpr Socket kInvalid = INVALID_SOCKET;
static void Close(Socket s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket = int;
constexpr Socket kInvalid = -1;
static void Close(Socket s) { close(s); }
#endif

static std::atomic<bool> g_tcp_nodelay_seen{false};

static Socket Connect(uint16_t port, uint32_t source = 0) {
  Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (source) {
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(source);
    if (s == kInvalid || bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
      if (s != kInvalid) Close(s);
      return kInvalid;
    }
  }
  sockaddr_in a{};
  a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(0x7f000001);
  if (s == kInvalid || connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
    if (s != kInvalid) Close(s);
    return kInvalid;
  }
  return s;
}

static bool Send(Socket s, const std::string& bytes) {
  size_t sent = 0;
#ifdef MSG_NOSIGNAL
  constexpr int flags = MSG_NOSIGNAL;
#else
  constexpr int flags = 0;
#endif
  while (sent < bytes.size()) {
    int n = send(s, bytes.data() + sent, static_cast<int>(bytes.size() - sent), flags);
    if (n <= 0) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

static std::string ReadUntil(Socket s, larecomp::online::http::Deadline deadline) {
  namespace http = larecomp::online::http;
  std::string result;
  while (result.find("\r\n\r\n") == std::string::npos && http::Ready(s, false, deadline)) {
    char data[1024];
    const int n = recv(s, data, sizeof(data), 0);
    if (n <= 0) break;
    result.append(data, n);
  }
  return result;
}

static std::string Read(Socket s, int seconds) {
  return ReadUntil(s, larecomp::online::http::Clock::now() + std::chrono::seconds(seconds));
}

#ifdef __APPLE__
// macOS has only 127.0.0.1 by default. Exercise the real connection pool with
// distinct peer keys while using that address for all of the TCP sockets.
static bool PromptReject() {
  namespace http = larecomp::online::http;
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(0x7f000001);
  if (listener == kInvalid || bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
      listen(listener, 16) != 0) return false;
  socklen_t len = sizeof(local);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&local), &len) != 0) { Close(listener); return false; }
  std::atomic<bool> held_entered{false};
  std::vector<Socket> clients;
  bool ok = true;
  {
    http::Connections pool([&](Socket s, uint32_t ip, http::Deadline deadline, const http::Connections::Lease&) {
      if (ip == 1) held_entered = true;
      const auto request = ReadUntil(s, deadline);
      if (ip == 2 && request.find("\r\n\r\n") != std::string::npos)
        Send(s, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
      return false;
    }, 1, std::chrono::seconds(3), std::chrono::seconds(3));
    auto connect_and_accept = [&]() {
      Socket client = Connect(ntohs(local.sin_port));
      if (client == kInvalid) return kInvalid;
      Socket accepted = accept(listener, nullptr, nullptr);
      if (accepted == kInvalid) { Close(client); return kInvalid; }
      clients.push_back(client);
      return accepted;
    };
    Socket held = connect_and_accept();
    ok = held != kInvalid && pool.Add(held, 1) && Send(clients.back(), "GET / HTTP/1.1\r\n");
    const auto ready_by = http::Clock::now() + std::chrono::seconds(2);
    while (ok && !held_entered && http::Clock::now() < ready_by)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ok = ok && held_entered;
    const auto start = http::Clock::now();
    for (int i = 0; ok && i < 10; ++i) {
      Socket rejected = connect_and_accept();
      if (rejected == kInvalid) { ok = false; break; }
      if (pool.Add(rejected, 1)) { ok = false; break; }
      pool.Refuse(rejected);
    }
    Socket other = ok ? connect_and_accept() : kInvalid;
    ok = ok && other != kInvalid && pool.Add(other, 2) &&
         Send(clients.back(), "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n") &&
         Read(clients.back(), 3).find(" 200 ") != std::string::npos &&
         http::Clock::now() - start < std::chrono::milliseconds(1200);
    for (Socket client : clients) Close(client);
  }
  Close(listener);
  return ok;
}
#else
static bool PromptReject() {
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) return false;
  socklen_t len = sizeof(local);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&local), &len) != 0) return false;
  const uint16_t port = ntohs(local.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [](const auto&, auto&) {}, stop, &error, 0x7f000001, 1, 3000);
  });
  Socket held = kInvalid;
  for (int i = 0; i < 100 && held == kInvalid; ++i) {
    held = Connect(port);
    if (held == kInvalid) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  if (held != kInvalid) Send(held, "GET / HTTP/1.1\r\n");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto start = std::chrono::steady_clock::now();
  std::vector<Socket> over;
  for (int i = 0; i < 10; ++i) {
    Socket s = Connect(port);
    if (s != kInvalid) over.push_back(s);
  }
  Socket other = Connect(port, 0x7f000002);
  bool ok = held != kInvalid && over.size() == 10 && other != kInvalid &&
            Send(other, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n") &&
            Read(other, 3).find(" 200 ") != std::string::npos &&
            std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1200);
  if (other != kInvalid) Close(other);
  for (Socket s : over) Close(s);
  if (held != kInvalid) Close(held);
  stop = true;
  server.join();
  return ok && error.empty();
}
#endif

static bool RefusalWithLateRequest() {
  namespace http = larecomp::online::http;
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(0x7f000001);
  if (listener == kInvalid || bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
      listen(listener, 1) != 0) return false;
  socklen_t len = sizeof(local);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&local), &len) != 0) return false;
  Socket client = Connect(ntohs(local.sin_port));
  Socket accepted = client == kInvalid ? kInvalid : accept(listener, nullptr, nullptr);
  bool ok = client != kInvalid && accepted != kInvalid;
  {
    http::Connections pool([](Socket, uint32_t, http::Deadline, const http::Connections::Lease&) {
      return false;
    }, 16, std::chrono::seconds(30), std::chrono::seconds(3));
    if (ok) {
      pool.Refuse(accepted);
      ok = http::Ready(client, false, http::Clock::now() + std::chrono::seconds(2)) &&
           Send(client, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n") &&
           Read(client, 2).find(" 503 ") != std::string::npos;
    }
    if (client != kInvalid) Close(client);
  }
  Close(listener);
  return ok;
}

static bool DrainingLeaseCountsTowardPerIp() {
  namespace http = larecomp::online::http;
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(0x7f000001);
  if (listener == kInvalid || bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
      listen(listener, 8) != 0) {
    if (listener != kInvalid) Close(listener);
    return false;
  }
  socklen_t len = sizeof(local);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&local), &len) != 0) {
    Close(listener);
    return false;
  }
  const uint16_t port = ntohs(local.sin_port);
  bool ok = true;
  Socket client_a = kInvalid, client_b = kInvalid;
  {
    http::Connections pool([](Socket, uint32_t, http::Deadline, const http::Connections::Lease&) {
      return false;
    }, 1, std::chrono::seconds(5), std::chrono::milliseconds(10000), std::chrono::seconds(1), true);
    client_a = Connect(port);
    Socket accepted_a = client_a == kInvalid ? kInvalid : accept(listener, nullptr, nullptr);
    ok = client_a != kInvalid && accepted_a != kInvalid && pool.Add(accepted_a, 0x7f000002);
    if (ok) {
      Send(client_a, "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1048577\r\n\r\nx");
      ok = Read(client_a, 2).find(" 413 ") != std::string::npos;
    }
    bool admitted_b = true;
    if (ok) {
      client_b = Connect(port);
      Socket accepted_b = client_b == kInvalid ? kInvalid : accept(listener, nullptr, nullptr);
      if (accepted_b == kInvalid) {
        ok = false;
      } else {
        admitted_b = pool.Add(accepted_b, 0x7f000002);
        if (!admitted_b) pool.Refuse(accepted_b);
      }
    }
    ok = ok && !admitted_b;
    if (client_a != kInvalid) {
      Close(client_a);
      client_a = kInvalid;
    }
    if (client_b != kInvalid) {
      Close(client_b);
      client_b = kInvalid;
    }
  }
  if (client_a != kInvalid) Close(client_a);
  if (client_b != kInvalid) Close(client_b);
  Close(listener);
  return ok;
}

static bool AcceptRefusedDrainsCountTowardPerIp() {
  namespace http = larecomp::online::http;
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(0x7f000001);
  if (listener == kInvalid || bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
      listen(listener, 8) != 0) {
    if (listener != kInvalid) Close(listener);
    return false;
  }
  socklen_t len = sizeof(local);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&local), &len) != 0) {
    Close(listener);
    return false;
  }
  const uint16_t port = ntohs(local.sin_port);
  bool ok = true;
  Socket client_a = kInvalid, client_b = kInvalid, client_c = kInvalid;
  {
    http::Connections pool([](Socket, uint32_t, http::Deadline, const http::Connections::Lease&) {
      return false;
    }, 1, std::chrono::seconds(5), std::chrono::milliseconds(10000), std::chrono::seconds(1), true);
    client_a = Connect(port, 0x7f000002);
    Socket accepted_a = client_a == kInvalid ? kInvalid : accept(listener, nullptr, nullptr);
    ok = client_a != kInvalid && accepted_a != kInvalid && pool.Add(accepted_a, htonl(0x7f000002));
    if (ok) {
      Send(client_a, "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1048577\r\n\r\nx");
      ok = Read(client_a, 2).find(" 413 ") != std::string::npos;
    }
    if (ok) {
      client_b = Connect(port, 0x7f000002);
      Socket accepted_b = client_b == kInvalid ? kInvalid : accept(listener, nullptr, nullptr);
      if (accepted_b == kInvalid) {
        ok = false;
      } else {
        pool.Refuse(accepted_b);
      }
    }
    if (client_a != kInvalid) {
      Close(client_a);
      client_a = kInvalid;
    }
    bool admitted_c = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (ok && !admitted_c && std::chrono::steady_clock::now() < deadline) {
      client_c = Connect(port, 0x7f000002);
      Socket accepted_c = client_c == kInvalid ? kInvalid : accept(listener, nullptr, nullptr);
      if (client_c == kInvalid || accepted_c == kInvalid) {
        ok = false;
        break;
      }
      admitted_c = pool.Add(accepted_c, htonl(0x7f000002));
      if (admitted_c) break;
      Close(accepted_c);
      Close(client_c);
      client_c = kInvalid;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ok = ok && !admitted_c;
    if (client_b != kInvalid) {
      Close(client_b);
      client_b = kInvalid;
    }
  }
  if (client_a != kInvalid) Close(client_a);
  if (client_b != kInvalid) Close(client_b);
  if (client_c != kInvalid) Close(client_c);
  Close(listener);
  return ok;
}

static bool ExcessRejectDrainsQueuedBytes() {
  namespace http = larecomp::online::http;
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(0x7f000001);
  if (listener == kInvalid || bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
      listen(listener, 64) != 0) {
    if (listener != kInvalid) Close(listener);
    return false;
  }
  socklen_t len = sizeof(local);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&local), &len) != 0) {
    Close(listener);
    return false;
  }
  const uint16_t port = ntohs(local.sin_port);
  std::vector<Socket> clients;
  bool ok = true;
  {
    http::Connections pool([](Socket, uint32_t, http::Deadline, const http::Connections::Lease&) {
      return false;
    }, 64, std::chrono::seconds(5), std::chrono::milliseconds(500), std::chrono::seconds(1), true);
    for (int i = 0; i < 33 && ok; ++i) {
      Socket client = Connect(port);
      Socket accepted = client == kInvalid ? kInvalid : accept(listener, nullptr, nullptr);
      if (client == kInvalid || accepted == kInvalid || !pool.Add(accepted, 0x7f000002)) {
        if (client != kInvalid) Close(client);
        ok = false;
        break;
      }
      clients.push_back(client);
    }
    if (ok) {
      const std::string head =
          "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1048577\r\n\r\n";
      for (size_t i = 0; i + 1 < clients.size(); ++i) Send(clients[i], head);
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      std::string request = head;
      request.append(32768, 'x');
      const bool sent = Send(clients.back(), request);
      const std::string reply = sent ? Read(clients.back(), 3) : std::string();
      bool clean_end = false;
      if (sent && reply.find(" 413 ") != std::string::npos) {
        const auto deadline = http::Clock::now() + std::chrono::seconds(1);
        while (http::Ready(clients.back(), false, deadline)) {
          char byte = 0;
          const int n = recv(clients.back(), &byte, 1, 0);
          if (n == 0) {
            clean_end = true;
            break;
          }
          if (n < 0) break;
        }
      }
      ok = sent && reply.find(" 413 ") != std::string::npos && clean_end;
    }
  }
  for (Socket client : clients) Close(client);
  Close(listener);
  return ok;
}

static bool ResponseDuringStopGetsGrace() {
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
    if (probe != kInvalid) Close(probe);
    return false;
  }
  socklen_t len = sizeof(local);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&local), &len) != 0) {
    Close(probe);
    return false;
  }
  const uint16_t port = ntohs(local.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto&, auto& response) {
      entered = true;
      while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
      response.status = 200;
      response.body = {'o', 'k'};
      response.content_type = "text/plain";
    }, stop, &error, 0x7f000001, 4, 5000);
  });
  Socket client = kInvalid;
  for (int i = 0; i < 100 && client == kInvalid; ++i) {
    client = Connect(port);
    if (client == kInvalid) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  bool ok = client != kInvalid && Send(client, "GET /slow HTTP/1.1\r\nHost: localhost\r\n\r\n");
  const auto entered_by = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (ok && !entered.load() && std::chrono::steady_clock::now() < entered_by)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  ok = ok && entered.load();
  stop = true;
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  release = true;
  const std::string reply = ok ? Read(client, 3) : std::string();
  ok = ok && reply.find(" 200 ") != std::string::npos &&
       reply.find("Content-Type: text/plain") != std::string::npos;
  if (client != kInvalid) Close(client);
  release = true;
  stop = true;
  server.join();
  return ok && error.empty();
}

static bool QueueCheck(bool check_deadline) {
  namespace http = larecomp::online::http;
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(0x7f000001);
  if (listener == kInvalid || bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
      listen(listener, 16) != 0) return false;
  socklen_t len = sizeof(local);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&local), &len) != 0) return false;
  std::atomic<int> entered{0};
  std::atomic<int64_t> remaining_ms{0};
  std::mutex gate_mutex;
  std::condition_variable gate_cv;
  bool release = false;
  std::vector<Socket> clients;
  bool ok = true;
  {
    http::Connections pool([&](Socket, uint32_t, http::Deadline deadline, const http::Connections::Lease&) {
      const int index = entered.fetch_add(1);
      if (index < 8) {
        std::unique_lock<std::mutex> lock(gate_mutex);
        gate_cv.wait_for(lock, std::chrono::seconds(5), [&] { return release; });
      } else {
        remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - http::Clock::now()).count();
      }
      return false;
    }, 16, std::chrono::milliseconds(1000));
    for (int i = 0; i < 9; ++i) {
      Socket client = Connect(ntohs(local.sin_port));
      Socket accepted = client != kInvalid ? accept(listener, nullptr, nullptr) : kInvalid;
      if (client == kInvalid || accepted == kInvalid || !pool.Add(accepted, static_cast<uint32_t>(i + 1))) { ok = false; break; }
      if (i == 0) {
        int enabled = 0;
        socklen_t option_size = sizeof(enabled);
        g_tcp_nodelay_seen = getsockopt(accepted, IPPROTO_TCP, TCP_NODELAY,
                                        reinterpret_cast<char*>(&enabled), &option_size) == 0 && enabled != 0;
      }
      clients.push_back(client);
      if (i == 7) {
        const auto end = http::Clock::now() + std::chrono::seconds(2);
        while (entered.load() < 8 && http::Clock::now() < end)
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ok = ok && entered.load() == 8;
      }
    }
    if (ok && check_deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      { std::lock_guard<std::mutex> lock(gate_mutex); release = true; }
      gate_cv.notify_all();
      const auto end = http::Clock::now() + std::chrono::seconds(2);
      while (remaining_ms.load() == 0 && http::Clock::now() < end)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      ok = entered.load() == 9 && remaining_ms.load() >= 900;
    } else if (ok) {
      ok = Read(clients.back(), 3).find(" 503 ") != std::string::npos;
    }
    { std::lock_guard<std::mutex> lock(gate_mutex); release = true; }
    gate_cv.notify_all();
  }
  for (Socket s : clients) Close(s);
  Close(listener);
  return ok;
}

static bool FairWorkers() {
  namespace http = larecomp::online::http;
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(0x7f000001);
  if (listener == kInvalid || bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 ||
      listen(listener, 16) != 0) return false;
  socklen_t len = sizeof(a);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&a), &len) != 0) return false;
  std::atomic<int> first{0}, second{0};
  std::mutex mutex;
  std::condition_variable cv;
  bool release = false, ok = true;
  std::vector<Socket> clients;
  {
    http::Connections pool([&](Socket, uint32_t ip, http::Deadline, const http::Connections::Lease&) {
      if (ip == 1) {
        ++first;
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait_for(lock, std::chrono::seconds(5), [&] { return release; });
      } else ++second;
      return false;
    }, 16, std::chrono::seconds(30), std::chrono::milliseconds(200), std::chrono::seconds(5));
    for (int i = 0; i < 5; ++i) {
      Socket client = Connect(ntohs(a.sin_port));
      Socket accepted = client == kInvalid ? kInvalid : accept(listener, nullptr, nullptr);
      if (client == kInvalid || accepted == kInvalid || !pool.Add(accepted, i == 4 ? 2 : 1)) { ok = false; break; }
      clients.push_back(client);
    }
    const auto end = http::Clock::now() + std::chrono::seconds(3);
    while ((first.load() < 3 || second.load() == 0) && http::Clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ok = ok && first.load() == 3 && second.load() == 1;
    { std::lock_guard<std::mutex> lock(mutex); release = true; }
    cv.notify_all();
  }
  for (Socket s : clients) Close(s);
  Close(listener);
  return ok;
}

static bool PoolTotalSockets() {
  namespace http = larecomp::online::http;
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(0x7f000001);
  if (listener == kInvalid || bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
      listen(listener, 64) != 0) return false;
  socklen_t len = sizeof(local);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&local), &len) != 0) return false;
  std::mutex gate_mutex;
  std::condition_variable gate_cv;
  bool release = false;
  std::vector<Socket> clients;
  bool ok = true;
  {
    http::Connections pool([&](Socket, uint32_t, http::Deadline, const http::Connections::Lease&) {
      std::unique_lock<std::mutex> lock(gate_mutex);
      gate_cv.wait_for(lock, std::chrono::seconds(5), [&] { return release; });
      return false;
    }, 64, std::chrono::seconds(5), std::chrono::milliseconds(200), std::chrono::seconds(5));
    for (int i = 0; i < 40; ++i) {
      Socket client = Connect(ntohs(local.sin_port));
      Socket accepted = client != kInvalid ? accept(listener, nullptr, nullptr) : kInvalid;
      if (client == kInvalid || accepted == kInvalid || !pool.Add(accepted, 1)) {
        if (client != kInvalid) clients.push_back(client);
        if (accepted != kInvalid) Close(accepted);
        ok = false;
        break;
      }
      clients.push_back(client);
    }
    { std::lock_guard<std::mutex> lock(gate_mutex); release = true; }
    gate_cv.notify_all();
  }
  for (Socket s : clients) Close(s);
  Close(listener);
  return ok;
}

// A server keeps serving while hundreds of connections wait silently for a request: the pool has
// room for more than 256, and the listen backlog takes a burst.
static bool ManyWaitingConnectionsLeaveRoom() {
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) return false;
  socklen_t len = sizeof(a);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&a), &len) != 0) return false;
  const uint16_t port = ntohs(a.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [](const auto&, auto& response) { response.body = {'o', 'k'}; }, stop,
                    &error, 0x7f000001, 400, 8000);
  });
  std::vector<Socket> waiting;
  bool ok = true;
  for (int i = 0; i < 100 && waiting.empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Socket first = Connect(port);
    if (first != kInvalid) waiting.push_back(first);
  }
  ok = !waiting.empty();
  for (int i = 1; ok && i < 300; ++i) {
    Socket s = Connect(port);
    if (s == kInvalid) { ok = false; break; }
    Send(s, "GET / HTTP/1.1\r\n");
    waiting.push_back(s);
  }
  // Let the server take every connection into its pool before the request that must fit.
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  if (ok) {
    const auto reply = rmr::net::Post("127.0.0.1", port, "/", {}, 2000, 2000);
    ok = reply.transport_ok && reply.status == 200;
  }
  for (Socket s : waiting) Close(s);
  stop = true;
  server.join();
  return ok && rmr::net::kServerListenBacklog >= 128;
}

static bool SlowUploadFits() {
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
  socklen_t len = sizeof(addr);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) { Close(probe); return false; }
  const uint16_t port = ntohs(addr.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<int> received{0};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto& request, auto& response) {
      received = static_cast<int>(request.body.size());
      response.body = request.body;
    }, stop, &error, 0x7f000001, rmr::net::kServerPerIp, rmr::net::kServerReadTimeoutMs);
  });
  Socket s = kInvalid;
  for (int i = 0; i < 100 && s == kInvalid; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    s = Connect(port);
  }
  bool ok = false;
  if (s != kInvalid) {
    const std::string head =
        "POST /upload HTTP/1.1\r\nHost: localhost\r\nContent-Length: 12\r\n\r\n";
    const auto start = std::chrono::steady_clock::now();
    ok = Send(s, head);
    for (int i = 0; ok && i < 12; ++i) {
      if (i > 0) std::this_thread::sleep_for(std::chrono::seconds(1));
      ok = Send(s, std::string(1, 'a'));
    }
    const std::string reply = Read(s, 4);
    ok = ok && reply.find(" 200 ") != std::string::npos && received.load() == 12 &&
         std::chrono::steady_clock::now() - start >= std::chrono::seconds(10);
    Close(s);
  }
  stop = true;
  server.join();
  return ok && error.empty();
}

static bool SlowHeadersDoNotOccupyWorkers() {
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
  socklen_t len = sizeof(addr);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) { Close(probe); return false; }
  const uint16_t port = ntohs(addr.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<int> handled{0};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto& request, auto& response) {
      ++handled;
      response.body = {'o', 'k'};
      response.content_type = "text/plain";
      (void)request;
    }, stop, &error, 0x7f000001, 6, 10000);
  });
  Socket probe_ready = kInvalid;
  for (int i = 0; i < 100 && probe_ready == kInvalid; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    probe_ready = Connect(port);
  }
  if (probe_ready != kInvalid) Close(probe_ready);
  std::vector<Socket> slow;
  bool ok = true;
  const uint32_t sources[] = {0x7f000002u, 0x7f000003u, 0x7f000004u};
  for (uint32_t source : sources) {
    for (int i = 0; i < 3; ++i) {
      Socket s = Connect(port, source);
      if (s == kInvalid || !Send(s, "GET /slow HTTP/1.1\r\nHost: localhost\r\nX: ")) {
        if (s != kInvalid) Close(s);
        ok = false;
        break;
      }
      slow.push_back(s);
    }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  const auto start = std::chrono::steady_clock::now();
  std::string reply;
  if (ok) {
    Socket fast = Connect(port);
    if (fast != kInvalid && Send(fast, "GET /fast HTTP/1.1\r\nHost: localhost\r\n\r\n")) {
      reply = Read(fast, 3);
    }
    if (fast != kInvalid) Close(fast);
  }
  const auto elapsed = std::chrono::steady_clock::now() - start;
  ok = ok && reply.find(" 200 ") != std::string::npos && handled.load() == 1 &&
       elapsed < std::chrono::seconds(1);
  for (Socket s : slow) Close(s);
  stop = true;
  server.join();
  return ok && error.empty();
}

static bool SlowBodiesDoNotOccupyWorkers() {
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
  socklen_t len = sizeof(addr);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) { Close(probe); return false; }
  const uint16_t port = ntohs(addr.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<int> handled{0};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto&, auto& response) {
      ++handled;
      response.body = {'o', 'k'};
      response.content_type = "text/plain";
    }, stop, &error, 0x7f000001, 6, 10000);
  });
  Socket ready = kInvalid;
  for (int i = 0; i < 100 && ready == kInvalid; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ready = Connect(port);
  }
  if (ready != kInvalid) Close(ready);
  std::vector<Socket> slow;
  bool ok = true;
  const std::string headers =
      "POST /slow HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1048576\r\n\r\nx";
  const uint32_t sources[] = {0x7f000002u, 0x7f000003u, 0x7f000004u};
  for (uint32_t source : sources) {
    for (int i = 0; i < 3; ++i) {
      Socket s = Connect(port, source);
      if (s == kInvalid || !Send(s, headers)) {
        if (s != kInvalid) Close(s);
        ok = false;
        break;
      }
      slow.push_back(s);
    }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  const auto start = std::chrono::steady_clock::now();
  std::string reply;
  if (ok) {
    Socket fast = Connect(port);
    if (fast != kInvalid && Send(fast, "GET /fast HTTP/1.1\r\nHost: localhost\r\n\r\n"))
      reply = Read(fast, 3);
    if (fast != kInvalid) Close(fast);
  }
  const auto elapsed = std::chrono::steady_clock::now() - start;
  ok = ok && reply.find(" 200 ") != std::string::npos && handled.load() == 1 &&
       elapsed < std::chrono::seconds(1);
  for (Socket s : slow) Close(s);
  stop = true;
  server.join();
  return ok && error.empty();
}

static bool OverCapBadRequestDoesNotStallHeaderLoop() {
  namespace http = larecomp::online::http;
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
  socklen_t len = sizeof(addr);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) { Close(probe); return false; }
  const uint16_t port = ntohs(addr.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<int> handled{0};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto&, auto& response) {
      ++handled;
      response.body = {'o', 'k'};
      response.content_type = "text/plain";
    }, stop, &error, 0x7f000001, 4, 10000);
  });
  Socket ready = kInvalid;
  for (int i = 0; i < 100 && ready == kInvalid; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ready = Connect(port);
  }
  if (ready != kInvalid) Close(ready);
  std::atomic<bool> attack_stop{false};
  std::atomic<int> attack_sent{0};
  std::vector<std::thread> attackers;
  for (int i = 0; i < 4; ++i) {
    attackers.emplace_back([&] {
      const std::string bad =
          "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1048577\r\n\r\n";
      while (!attack_stop.load()) {
        Socket s = Connect(port, 0x7f000002);
        if (s == kInvalid) {
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
          continue;
        }
        if (!Send(s, bad)) {
          Close(s);
          continue;
        }
        ++attack_sent;
        const auto hold_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (!attack_stop.load() && std::chrono::steady_clock::now() < hold_until) {
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        Close(s);
      }
    });
  }
  const auto attack_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (attack_sent.load() < 4 && std::chrono::steady_clock::now() < attack_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const auto start = std::chrono::steady_clock::now();
  std::string reply;
  Socket fast = Connect(port);
  if (fast != kInvalid && Send(fast, "GET /status HTTP/1.1\r\nHost: localhost\r\n\r\n"))
    reply = Read(fast, 3);
  if (fast != kInvalid) Close(fast);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  attack_stop = true;
  for (auto& attacker : attackers) attacker.join();
  const bool ok = attack_sent.load() >= 4 && reply.find(" 200 ") != std::string::npos && handled.load() == 1 &&
                  elapsed < std::chrono::milliseconds(500);
  stop = true;
  server.join();
  return ok && error.empty();
}

static bool SilentSocketsCutAtTenSeconds() {
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
  socklen_t len = sizeof(addr);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) { Close(probe); return false; }
  const uint16_t port = ntohs(addr.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<int> handled{0};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto&, auto&) { ++handled; }, stop, &error, 0x7f000001);
  });
  Socket silent_header = kInvalid;
  for (int i = 0; i < 100 && silent_header == kInvalid; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    silent_header = Connect(port);
  }
  Socket silent_body = silent_header == kInvalid ? kInvalid : Connect(port);
  bool ok = silent_header != kInvalid && silent_body != kInvalid;
  if (ok) {
    ok = Send(silent_body, "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\n\r\n");
  }
  const auto start = std::chrono::steady_clock::now();
  std::string header_reply, body_reply;
  if (ok) {
    header_reply = Read(silent_header, 15);
    body_reply = Read(silent_body, 15);
  }
  const auto elapsed = std::chrono::steady_clock::now() - start;
  if (silent_header != kInvalid) Close(silent_header);
  if (silent_body != kInvalid) Close(silent_body);
  stop = true;
  server.join();
  return ok && header_reply.find(" 400 ") != std::string::npos &&
         body_reply.find(" 400 ") != std::string::npos && handled.load() == 0 &&
         elapsed >= std::chrono::seconds(9) && elapsed <= std::chrono::seconds(13) && error.empty();
}

static bool PerRouteBodyCaps() {
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    if (probe != kInvalid) Close(probe);
    return false;
  }
  socklen_t len = sizeof(addr);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    Close(probe);
    return false;
  }
  const uint16_t port = ntohs(addr.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<int> handled{0};
  std::atomic<int> last_body{0};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto& request, auto& response) {
      ++handled;
      last_body = static_cast<int>(request.body.size());
      response.body = {'o', 'k'};
    }, stop, &error, 0x7f000001, 64, rmr::net::kServerReadTimeoutMs);
  });
  Socket ready = kInvalid;
  for (int i = 0; i < 100 && ready == kInvalid; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ready = Connect(port);
  }
  if (ready != kInvalid) Close(ready);
  bool ok = ready != kInvalid;
  auto refused_with_413 = [&](const std::string& head) {
    if (!ok) return;
    Socket s = Connect(port);
    const bool sent = s != kInvalid && Send(s, head);
    const std::string reply = sent ? Read(s, 3) : std::string();
    ok = sent && reply.find(" 413 ") != std::string::npos &&
         reply.find("Content-Length: 0") != std::string::npos;
    if (s != kInvalid) Close(s);
  };
  auto accepted_with_body = [&](const std::string& path, size_t size) {
    if (!ok) return;
    const int before = handled.load();
    Socket s = Connect(port);
    std::string request = "POST " + path + " HTTP/1.1\r\nHost: localhost\r\nContent-Length: " +
                          std::to_string(size) + "\r\n\r\n" + std::string(size, 'a');
    const bool sent = s != kInvalid && Send(s, request);
    const std::string reply = sent ? Read(s, 3) : std::string();
    ok = sent && reply.find(" 200 ") != std::string::npos && handled.load() == before + 1 &&
         last_body.load() == static_cast<int>(size);
    if (s != kInvalid) Close(s);
  };
  ok = ok && !rmr::client::RideRetrySafe(true, true, 413, false) &&
       rmr::client::RideRetrySafe(true, true, 400, false);
  if (!ok || rmr::net::DefaultRouteBodyLimit("POST", "/identity/v1") !=
                 rmr::net::kMasterIdentityBodyBytes) ok = false;
  if (!ok || rmr::net::DefaultRouteBodyLimit("POST", "/servers") !=
                 rmr::net::kSmallRouteBodyBytes) ok = false;
  if (!ok || rmr::net::DefaultRouteBodyLimit("POST", "/lb/v1") !=
                 rmr::net::kLeaderboardBodyBytes) ok = false;
  if (!ok || rmr::net::DefaultRouteBodyLimit("POST", "/rmr/v1") !=
                 rmr::kMaxServerRequestBytes) ok = false;
  if (!ok) {
    stop = true;
    server.join();
    return false;
  }
  accepted_with_body("/servers", rmr::net::kSmallRouteBodyBytes);
  accepted_with_body("/identity/v1", rmr::net::kMasterIdentityBodyBytes);
  accepted_with_body("/lb/v1", rmr::net::kLeaderboardBodyBytes);
  accepted_with_body("/rmr/v1", rmr::kMaxServerRequestBytes);
  const int before_refusals = handled.load();
  refused_with_413("POST /identity/v1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4097\r\n\r\n");
  refused_with_413("POST /identity/v1?x=1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4097\r\n\r\n");
  refused_with_413("POST /servers HTTP/1.1\r\nHost: localhost\r\nContent-Length: 257\r\n\r\n");
  refused_with_413("GET /servers?x=1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 257\r\n\r\n");
  refused_with_413("POST /lb/v1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4097\r\n\r\n");
  refused_with_413("POST /lb/v1?x=1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4097\r\n\r\n");
  refused_with_413("POST /rmr/v1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 418815\r\n\r\n");
  refused_with_413("POST /rmr/v1?x=1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 418815\r\n\r\n");
  refused_with_413("GET /rmr/v1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 257\r\n\r\n");
  ok = ok && handled.load() == before_refusals;
  stop = true;
  server.join();
  return ok && error.empty();
}

static int BlockedWrite() {
#ifdef _WIN32
  WSASetLastError(WSAEWOULDBLOCK);
#else
  errno = EAGAIN;
#endif
  return -1;
}

static bool StalledPhotoSend(bool writable) {
  namespace http = larecomp::online::http;
  using namespace std::chrono_literals;
  int polls = 0, writes = 0;
  auto wait = [&](Socket, bool, http::Deadline) {
    ++polls;
    return writable ? 1 : 0;
  };
  auto write = [&](Socket, const char*, int, int) {
    ++writes;
    return BlockedWrite();
  };
  const auto deadline = http::Clock::now() + 80ms;
  const bool sent = http::SendProgress(kInvalid, "abc", 3, deadline, 10s, nullptr,
                                       16384, 3s, 2s, wait, write);
  // Even immediate returns must wait out the deadline without spinning.
  return !sent && http::Clock::now() >= deadline && polls > 0 && polls <= 16 &&
         writes == (writable ? polls : 0);
}

static bool InterruptedPhotoSend(bool early_timeout, bool would_block) {
  namespace http = larecomp::online::http;
  using namespace std::chrono_literals;
  int polls = 0;
  std::string received;
  auto wait = [&](Socket, bool, http::Deadline) {
    ++polls;
    return early_timeout && polls == 2 ? 0 : 1;
  };
  auto write = [&](Socket, const char* data, int, int) {
    if (would_block && received.size() == 1) {
      would_block = false;
      return BlockedWrite();
    }
    received.push_back(*data);
    return 1;
  };
  return http::SendProgress(kInvalid, "abc", 3, http::Clock::now() + 10s, 10s, nullptr,
                            16384, 3s, 2s, wait, write) && received == "abc" && polls == 4;
}

// A send() that takes a whole offer at once and takes no more until a reader at `rate` bytes per second has had
// it, as Windows does. A floor of 40,000 bytes per second is checked every half second.
static bool PacedSend(size_t rate) {
  namespace http = larecomp::online::http;
  using namespace std::chrono_literals;
  const std::string body(90000, 'x');
  auto free_at = http::Clock::now();
  size_t taken = 0, largest = 0;
  auto wait = [&](Socket, bool, http::Deadline until) {
    std::this_thread::sleep_until((std::min)(free_at, until));
    return http::Clock::now() >= free_at ? 1 : 0;
  };
  auto write = [&](Socket, const char*, int count, int) {
    if (http::Clock::now() < free_at) return BlockedWrite();
    free_at += std::chrono::microseconds(uint64_t(count) * 1000000ull / rate);
    taken += size_t(count);
    largest = (std::max)(largest, size_t(count));
    return count;
  };
  const bool sent = http::SendProgress(kInvalid, body.data(), body.size(), http::Clock::now() + 10s, 10s, nullptr,
                                       40000, 500ms, 0ms, wait, write);
  return sent && taken == body.size() && largest <= http::kSendChunkBytes;
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
  };
  check(InterruptedPhotoSend(true, false), "a short poll timeout preserves a partial photo send");
  check(InterruptedPhotoSend(false, true), "a blocked nonblocking send preserves the unsent bytes");
  check(StalledPhotoSend(false), "repeated early poll timeouts do not spin the sender");
  check(StalledPhotoSend(true), "persistent would-block does not spin the sender");
  check(PacedSend(60000), "a reader above the send rate floor gets all of it");
  check(!PacedSend(24000), "a reader below the send rate floor is cut off");
  check(rmr::net::kServerReadTimeoutMs <= 10000 && rmr::net::kServerReadTimeoutMs >= 5000,
        "server header deadline is lowered to 5-10 seconds");
  check(rmr::net::kServerBodyIdleTimeoutMs >= rmr::net::kServerReadTimeoutMs &&
            rmr::net::kServerBodyTotalTimeoutMs > rmr::net::kIoTimeoutMs &&
            uint64_t(rmr::net::kServerBodyTotalTimeoutMs) * 64000 / 8 / 1000 >= 410ull * 1024,
        "server body limits cover a legal slow upload and stay above the client timeout");
  check(rmr::net::kServerPerIp == 4, "default HTTP limit per address is four sockets");
  check(PoolTotalSockets(), "connection pool accepts more than 32 sockets");
  check(ManyWaitingConnectionsLeaveRoom(), "300 waiting connections leave room for another request");
  check(PromptReject(), "silent rejected peers do not delay another address");
  check(RefusalWithLateRequest(), "refused clients can send a request and read HTTP 503");
  check(DrainingLeaseCountsTowardPerIp(), "draining sockets keep their per-IP slot until the drain ends");
  const bool loopback2 = SecondLoopbackAvailable();
  auto check_second = [&](bool ok, const char* name) {
    if (!loopback2) {
      SkipSecondLoopback(name);
      return;
    }
    check(ok, name);
  };
  check_second(loopback2 && AcceptRefusedDrainsCountTowardPerIp(),
               "accept-refused drains are charged to their address until they end");
  check(ExcessRejectDrainsQueuedBytes(), "an excess reject socket drains queued bytes before closing");
  check(ResponseDuringStopGetsGrace(), "a response already being handled gets a short stop grace");
  check(FairWorkers(), "one address cannot occupy more than three workers");
  check(QueueCheck(true), "read deadline starts when a worker takes the connection");
  check(g_tcp_nodelay_seen, "accepted HTTP sockets use TCP_NODELAY");
  check(QueueCheck(false), "a connection left in the queue receives HTTP 503");
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) return 1;
  socklen_t len = sizeof(a);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&a), &len) != 0) return 1;
  const uint16_t port = ntohs(a.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<int> handled{0};
  std::atomic<int> last_body{0};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto& request, auto& response) {
      ++handled;
      last_body = static_cast<int>(request.body.size());
      response.body = request.body;
    }, stop, &error, 0x7f000001, 3, 3000);
  });
  Socket slow = kInvalid;
  for (int i = 0; i < 100 && slow == kInvalid; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    slow = Connect(port);
  }
  check(slow != kInvalid, "server starts on loopback");
  if (slow != kInvalid) {
    Send(slow, "POST / HTTP/1.1\r\nContent-Length: 100\r\n");
    const auto reply = rmr::net::Post("127.0.0.1", port, "/", {'o', 'k'}, 1000, 1000);
    check(reply.transport_ok && reply.status == 200 && reply.body == std::vector<uint8_t>({'o', 'k'}),
          "slow connection does not block another request");
    Close(slow);
  }
  {
    Socket s = Connect(port);
    const std::string body(20000, 'b');
    const bool first = s != kInvalid && Send(s, "POST / HTTP/1.1\r\nContent-Len");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    check(first && Send(s, "gth: 20000\r\n\r\n" + body), "send split header with body");
    check(Read(s, 3).find(" 200 ") != std::string::npos, "body bytes do not count against header limit");
    Close(s);
  }
  {
    const int before = handled.load();
    Socket s = Connect(port);
    const bool sent = s != kInvalid &&
                      Send(s, "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\n\r\n"
                               "abcEXTRA-PIPELINED-BYTES");
    const std::string reply = sent ? Read(s, 3) : std::string();
    check(sent && reply.find(" 200 ") != std::string::npos && handled.load() == before + 1 &&
              last_body.load() == 3,
          "bytes after the declared body are ignored");
    if (s != kInvalid) Close(s);
  }
  {
    const int before = handled.load();
    Socket s = Connect(port);
    const bool sent = s != kInvalid &&
                      Send(s, "GET /one HTTP/1.1\r\nHost: localhost\r\n\r\n"
                               "GET /two HTTP/1.1\r\nHost: localhost\r\n\r\n");
    const std::string reply = sent ? Read(s, 3) : std::string();
    check(sent && reply.find(" 400 ") != std::string::npos && handled.load() == before,
          "pipelined bytes after a request without a body length are rejected");
    if (s != kInvalid) Close(s);
  }
  {
    const int before = handled.load();
    Socket s = Connect(port);
    std::string request =
        "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1048577\r\n\r\n";
    request.append(65536, 'x');
    const bool sent = s != kInvalid && Send(s, request);
    const std::string reply = sent ? Read(s, 3) : std::string();
    check(sent && reply.find(" 413 ") != std::string::npos && handled.load() == before,
          "an over-cap Content-Length gets HTTP 413 before its body with unread bytes queued");
    if (s != kInvalid) Close(s);
  }
  {
    namespace http = larecomp::online::http;
    Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(0x7f000001);
    bool ok = listener != kInvalid && bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0 &&
              listen(listener, 1) == 0;
    socklen_t size = sizeof(local);
    ok = ok && getsockname(listener, reinterpret_cast<sockaddr*>(&local), &size) == 0;
    Socket reader = ok ? Connect(ntohs(local.sin_port)) : kInvalid;
    Socket writer = reader != kInvalid ? accept(listener, nullptr, nullptr) : kInvalid;
    if (listener != kInvalid) Close(listener);
    const std::string data(16 * 1024 * 1024, 'x');
    const auto start = http::Clock::now();
    ok = writer != kInvalid && http::Nonblocking(writer) &&
         !http::Send(writer, data.data(), data.size(), start + std::chrono::milliseconds(200));
    check(ok && http::Clock::now() - start < std::chrono::seconds(2),
          "total write deadline stops a non-reading peer");
    if (writer != kInvalid) Close(writer);
    if (reader != kInvalid) Close(reader);
  }
  {
    const int before = handled.load();
    Socket s = Connect(port);
    const std::string request = "POST / HTTP/1.1\r\nX: " + std::string(17000, 'a') + "\r\n\r\n";
    Send(s, request);
    check(Read(s, 3).find(" 400 ") != std::string::npos && handled.load() == before,
          "oversized header rejected before handler");
    namespace http = larecomp::online::http;
    char byte;
    check(http::Ready(s, false, http::Clock::now() + std::chrono::seconds(3)) && recv(s, &byte, 1, 0) == 0,
          "oversized-header connection closes");
    Close(s);
  }
  {
    bool released = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!released && std::chrono::steady_clock::now() < deadline) {
      const auto reply = rmr::net::Post("127.0.0.1", port, "/", {}, 500, 500);
      released = reply.transport_ok && reply.status == 200;
      if (!released) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    check(released, "oversized-header lease is released before the cap test");
  }
  {
    std::vector<Socket> open;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool admitted = false;
    rmr::net::PostResult reply;
    while (!admitted && std::chrono::steady_clock::now() < deadline) {
      for (int i = 0; i < 3; ++i) {
        Socket s = Connect(port);
        if (s != kInvalid) { Send(s, "GET / HTTP/1.1\r\n"); open.push_back(s); }
      }
      if (open.size() == 3) reply = rmr::net::Post("127.0.0.1", port, "/", {}, 500, 500);
      admitted = open.size() == 3 && reply.transport_ok && reply.status == 503;
      if (admitted) {
        for (Socket s : open) admitted = Send(s, "\r\n") && admitted;
        for (Socket s : open) admitted = (ReadUntil(s, deadline).find(" 200 ") != std::string::npos) && admitted;
      }
      if (!admitted) {
        for (Socket s : open) Close(s);
        open.clear();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    }
    if (!(reply.transport_ok && reply.status == 503))
      std::printf("cap reply: open=%zu transport=%d status=%d error=%s\n", open.size(),
                  reply.transport_ok, reply.status, reply.error.c_str());
    check(admitted && open.size() == 3 && reply.transport_ok && reply.status == 503,
          "configured per-IP cap rejects a fourth open connection with HTTP 503");
    for (Socket s : open) Close(s);
  }
  {
    bool released = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!released && std::chrono::steady_clock::now() < deadline) {
      const auto reply = rmr::net::Post("127.0.0.1", port, "/", {}, 500, 500);
      released = reply.transport_ok && reply.status == 200;
      if (!released) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    check(released, "closed connections release their per-IP slots");
  }
  {
    Socket s = Connect(port);
    Send(s, "GET / HTTP/1.1\r\nX: ");
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 4; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      Send(s, "x");
    }
    const std::string reply = Read(s, 5);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    check(elapsed < std::chrono::seconds(5) && reply.find(" 400 ") != std::string::npos,
          "total read deadline expires despite trickle");
    Close(s);
  }
  stop = true;
  server.join();
  check(error.empty(), "server stopped normally");
  check_second(loopback2 && SlowHeadersDoNotOccupyWorkers(), "slow headers on three addresses do not starve a fourth");
  check_second(loopback2 && SlowBodiesDoNotOccupyWorkers(), "slow bodies on three addresses do not starve a fourth");
  check_second(loopback2 && OverCapBadRequestDoesNotStallHeaderLoop(),
               "repeated over-cap requests from one address do not stall other clients");
  check(SlowUploadFits(), "a legal body trickled over 12 seconds succeeds");
  check(SilentSocketsCutAtTenSeconds(), "silent header and body sockets are cut at 10 seconds");
  check(PerRouteBodyCaps(), "per-route body caps refuse oversized bodies with 413 before reading them");
  std::printf("HTTP server limits: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}

// Standalone, from this folder: clang++ -std=c++20 -pthread http_server_test.cpp
// rate_my_ride/rmr_net.cpp rate_my_ride/rmr_protocol.cpp -o http_server_test
// On Windows link ws2_32 instead of -pthread.
#include "rate_my_ride/rmr_net.h"
#include "http_connections.h"

#include <atomic>
#include <chrono>
#include <cstdio>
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

static Socket Connect(uint16_t port) {
  Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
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
  while (sent < bytes.size()) {
    int n = send(s, bytes.data() + sent, static_cast<int>(bytes.size() - sent), 0);
    if (n <= 0) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

static std::string Read(Socket s, int seconds) {
  fd_set fds;
  FD_ZERO(&fds); FD_SET(s, &fds);
  timeval tv{seconds, 0};
  if (select(static_cast<int>(s + 1), &fds, nullptr, nullptr, &tv) <= 0) return {};
  char data[1024];
  const int n = recv(s, data, sizeof(data), 0);
  return n > 0 ? std::string(data, n) : std::string();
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
  Socket probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == kInvalid || bind(probe, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) return 1;
  socklen_t len = sizeof(a);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&a), &len) != 0) return 1;
  const uint16_t port = ntohs(a.sin_port);
  Close(probe);
  std::atomic<bool> stop{false};
  std::atomic<int> handled{0};
  std::string error;
  std::thread server([&] {
    rmr::net::Serve(port, [&](const auto& request, auto& response) {
      ++handled;
      response.body = request.body;
    }, stop, &error, 0x7f000001);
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
    Close(s);
  }
  {
    std::vector<Socket> open;
    for (int i = 0; i < 4; ++i) {
      Socket s = Connect(port);
      if (s != kInvalid) { Send(s, "GET / HTTP/1.1\r\n"); open.push_back(s); }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto reply = rmr::net::Post("127.0.0.1", port, "/", {}, 1000, 1000);
    check(open.size() == 4 && !reply.transport_ok, "per-IP cap rejects a fifth open connection");
    for (Socket s : open) Close(s);
  }
  {
    Socket s = Connect(port);
    Send(s, "GET / HTTP/1.1\r\nX: ");
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 4; ++i) {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      Send(s, "x");
    }
    const std::string reply = Read(s, 5);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    check(elapsed < std::chrono::seconds(13) && reply.find(" 400 ") != std::string::npos,
          "total read deadline expires despite trickle");
    Close(s);
  }
  stop = true;
  server.join();
  check(error.empty(), "server stopped normally");
  std::printf("HTTP server limits: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}

// Standalone, from this folder: clang++ -std=c++20 -pthread relay_http_test.cpp
// ../../../../thirdparty/monocypher/monocypher.c -o relay_http_test
// On Windows link ws2_32 instead of -pthread.
// Exercise the actual relay HTTP listener in this process; it is intentionally
// detached because the production relay's listener lives for the process lifetime.
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main

static socket_t TestConnect(uint16_t port) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(0x7f000001);
  if (s == INVALID_SOCKET || connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    if (s != INVALID_SOCKET) LARECOMP_CLOSESOCK(s);
    return INVALID_SOCKET;
  }
  return s;
}

static std::string TestRead(socket_t s, int seconds) {
  fd_set fds;
  FD_ZERO(&fds); FD_SET(s, &fds);
  timeval tv{seconds, 0};
  if (select(static_cast<int>(s + 1), &fds, nullptr, nullptr, &tv) <= 0) return {};
  char buf[512];
  const int n = recv(s, buf, sizeof(buf), 0);
  return n > 0 ? std::string(buf, n) : std::string();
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
  socket_t probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{};
  addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == INVALID_SOCKET || bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return 1;
  socklen_t len = sizeof(addr);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return 1;
  const uint16_t port = ntohs(addr.sin_port);
  LARECOMP_CLOSESOCK(probe);
  g_token = "local-test-token";
  std::thread(HttpServer, port, htonl(0x7f000001)).detach();
  for (int i = 0; i < 100 && !g_http_bound; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  check(g_http_bound, "relay HTTP listener starts on loopback");
  socket_t slow = TestConnect(port);
  if (slow != INVALID_SOCKET) send(slow, "GET / HTTP/1.1\r\n", 16, 0);
  socket_t other = TestConnect(port);
  const std::string request = "GET /mods/manifest HTTP/1.1\r\nHost: localhost\r\n\r\n";
  if (other != INVALID_SOCKET) send(other, request.data(), static_cast<int>(request.size()), 0);
  check(other != INVALID_SOCKET && TestRead(other, 2).find(" 200 ") != std::string::npos,
        "slow relay connection does not block public mod manifest");
  if (other != INVALID_SOCKET) LARECOMP_CLOSESOCK(other);
  if (slow != INVALID_SOCKET) LARECOMP_CLOSESOCK(slow);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  std::vector<socket_t> open;
  for (int i = 0; i < 4; ++i) {
    socket_t s = TestConnect(port);
    if (s != INVALID_SOCKET) { send(s, "GET / HTTP/1.1\r\n", 16, 0); open.push_back(s); }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  socket_t fifth = TestConnect(port);
  if (fifth != INVALID_SOCKET) send(fifth, request.data(), static_cast<int>(request.size()), 0);
  check(open.size() == 4 && fifth != INVALID_SOCKET && TestRead(fifth, 2).empty(),
        "relay per-IP cap rejects a fifth connection");
  if (fifth != INVALID_SOCKET) LARECOMP_CLOSESOCK(fifth);
  for (socket_t s : open) LARECOMP_CLOSESOCK(s);
  std::printf("relay HTTP limits: %d failure(s)\n", failures);
  std::fflush(stdout);
  std::_Exit(failures ? 1 : 0);
}

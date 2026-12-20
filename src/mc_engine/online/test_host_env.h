#pragma once

// Host checks shared by the online server tests. macOS has only 127.0.0.1 on
// loopback by default and a low open-file soft limit, so tests that need a
// second loopback address say SKIP there and tests that open many sockets
// raise the soft limit to the hard limit.

#include <cstdio>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

inline bool SecondLoopbackAvailable() {
  static const bool available = [] {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000002);
#if defined(_WIN32)
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const bool ok = s != INVALID_SOCKET && bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    if (s != INVALID_SOCKET) closesocket(s);
#else
    const int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const bool ok = s >= 0 && bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    if (s >= 0) close(s);
#endif
    return ok;
  }();
  return available;
}

inline void SkipSecondLoopback(const char* name) {
  std::printf("SKIP: %s: needs a second loopback address (127.0.0.2 cannot be bound on this system)\n", name);
}

inline void RaiseOpenFileLimit() {
#if !defined(_WIN32)
  rlimit limit{};
  if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur < limit.rlim_max) {
    limit.rlim_cur = limit.rlim_max;
    setrlimit(RLIMIT_NOFILE, &limit);
  }
#endif
}

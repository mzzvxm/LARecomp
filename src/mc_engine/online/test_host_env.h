#pragma once

// Host checks shared by the online server tests. macOS has only 127.0.0.1 on
// loopback by default and a low open-file soft limit, so tests that need a
// second loopback address say SKIP there and tests that open many sockets
// raise the soft limit to the hard limit.

#include <cstdio>

#if !defined(_WIN32)
#include <limits.h>
#include <sys/resource.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <arpa/inet.h>
#include <sys/socket.h>
#endif
#endif

inline bool SecondLoopbackAvailable() {
#if defined(__APPLE__)
  static const bool available = [] {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000002);
    const int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const bool ok = s >= 0 && bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    if (s >= 0) close(s);
    return ok;
  }();
  return available;
#else
  return true;
#endif
}

inline void SkipSecondLoopback(const char* name) {
  std::printf("SKIP: %s: needs a second loopback address (127.0.0.2 cannot be bound on this system)\n", name);
}

inline void RaiseOpenFileLimit() {
#if !defined(_WIN32)
  rlimit limit{};
  if (getrlimit(RLIMIT_NOFILE, &limit) != 0) {
    std::printf("open-file limit unchanged: getrlimit failed\n");
    return;
  }
  rlim_t want = limit.rlim_max;
#if defined(__APPLE__)
  if (want == RLIM_INFINITY) want = static_cast<rlim_t>(OPEN_MAX);
#endif
  if (limit.rlim_cur >= want) {
    std::printf("open-file soft limit stays %llu\n", static_cast<unsigned long long>(limit.rlim_cur));
    return;
  }
  rlimit updated = limit;
  updated.rlim_cur = want;
  if (setrlimit(RLIMIT_NOFILE, &updated) != 0) {
    std::printf("open-file soft limit stays %llu: setrlimit to %llu failed\n",
                static_cast<unsigned long long>(limit.rlim_cur), static_cast<unsigned long long>(want));
    return;
  }
  std::printf("open-file soft limit set to %llu\n", static_cast<unsigned long long>(want));
#endif
}

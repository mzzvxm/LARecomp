#pragma once
//
// systemd socket activation without libsystemd: when LISTEN_PID names this
// process and LISTEN_FDS is at least 1, the service receives already-bound
// sockets at descriptors 3 through 3 + LISTEN_FDS - 1. Otherwise the caller
// binds its sockets as usual.
//

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "server_status.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace larecomp::online {

#if defined(_WIN32)
using ActivatedSocket = SOCKET;
inline constexpr ActivatedSocket kNoActivatedSocket = INVALID_SOCKET;
#else
using ActivatedSocket = int;
inline constexpr ActivatedSocket kNoActivatedSocket = -1;
#endif

struct ActivatedSockets {
  bool requested = false;  // LISTEN_PID matched and LISTEN_FDS >= 1
  std::vector<ActivatedSocket> sockets;
  std::string error;
};

inline bool ParseListenNumber(const char* text, long* value) {
  if (!text || !*text) return false;
  char* end = nullptr;
  errno = 0;
  const long parsed = std::strtol(text, &end, 10);
  if (errno != 0 || !end || *end != '\0' || parsed < 0) return false;
  *value = parsed;
  return true;
}

inline void ClearListenEnvironment() {
#if defined(_WIN32)
  _putenv_s("LISTEN_PID", "");
  _putenv_s("LISTEN_FDS", "");
  _putenv_s("LISTEN_FDNAMES", "");
#else
  unsetenv("LISTEN_PID");
  unsetenv("LISTEN_FDS");
  unsetenv("LISTEN_FDNAMES");
#endif
}

inline bool ActivatedSocketIsIpv4(ActivatedSocket s) {
  sockaddr_storage address{};
  socklen_t length = sizeof(address);
  if (getsockname(s, reinterpret_cast<sockaddr*>(&address), &length) != 0) return false;
  return address.ss_family == AF_INET;
}

inline bool ActivatedSocketIsListeningTcp(ActivatedSocket s) {
  int type = 0;
  socklen_t type_len = sizeof(type);
  if (getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &type_len) != 0 ||
      type != SOCK_STREAM)
    return false;
  int accepting = 0;
  socklen_t accepting_len = sizeof(accepting);
  if (getsockopt(s, SOL_SOCKET, SO_ACCEPTCONN, reinterpret_cast<char*>(&accepting), &accepting_len) != 0 ||
      accepting == 0)
    return false;
  return true;
}

inline bool ActivatedSocketIsDatagram(ActivatedSocket s) {
  int type = 0;
  socklen_t type_len = sizeof(type);
  return getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &type_len) == 0 &&
         type == SOCK_DGRAM;
}

inline ActivatedSockets InheritedListenSockets() {
  ActivatedSockets out;
  std::string pid_text;
  std::string fds_text;
  if (const char* value = std::getenv("LISTEN_PID")) pid_text = value;
  if (const char* value = std::getenv("LISTEN_FDS")) fds_text = value;
  ClearListenEnvironment();
  if (pid_text.empty() || fds_text.empty()) return out;
  long listen_pid = 0;
  long count = 0;
  if (!ParseListenNumber(pid_text.c_str(), &listen_pid) ||
      !ParseListenNumber(fds_text.c_str(), &count))
    return out;
  if (listen_pid != CurrentProcessId()) return out;
  if (count < 1) return out;
  out.requested = true;
  if (count > 64) {
    out.error = "LISTEN_FDS is too large";
    return out;
  }
  for (long i = 0; i < count; ++i) {
    const int fd = 3 + static_cast<int>(i);
#if defined(_WIN32)
    const intptr_t handle = _get_osfhandle(fd);
    if (handle == -1) {
      out.error = "inherited descriptor " + std::to_string(fd) + " is not open";
      return out;
    }
    const SOCKET s = static_cast<SOCKET>(static_cast<uintptr_t>(handle));
#else
    const int s = fd;
    if (fcntl(fd, F_GETFD) == -1) {
      out.error = "inherited descriptor " + std::to_string(fd) + " is not open";
      return out;
    }
#endif
    int type = 0;
#if defined(_WIN32)
    int type_len = sizeof(type);
#else
    socklen_t type_len = sizeof(type);
#endif
    if (getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &type_len) != 0) {
      out.error = "inherited descriptor " + std::to_string(fd) + " is not a socket";
      return out;
    }
    out.sockets.push_back(s);
  }
  return out;
}

}  // namespace larecomp::online

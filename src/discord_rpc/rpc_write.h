#pragma once

// Writes to Discord's IPC stream socket without letting a closed Discord end
// the game with SIGPIPE. Linux uses the send flag and macOS sets the socket
// option; see online/socket_safety.h.

#include "../mc_engine/online/socket_safety.h"

#if !defined(_WIN32)
#include <cerrno>
#include <cstddef>
#include <sys/socket.h>

namespace larecomp::discord_rpc {

inline bool WriteAllToSocket(int fd, const void* buf, size_t len) {
  const char* ptr = static_cast<const char*>(buf);
  while (len > 0) {
    const ssize_t n = ::send(fd, ptr, len, larecomp::online::SendFlags());
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    ptr += n;
    len -= static_cast<size_t>(n);
  }
  return true;
}

}  // namespace larecomp::discord_rpc
#endif

#pragma once

// Socket sends that must not end the process with SIGPIPE when the peer has
// already closed. Linux and other systems with MSG_NOSIGNAL pass it as a send
// flag; macOS has no MSG_NOSIGNAL and needs SO_NOSIGPIPE on the socket.

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <sys/types.h>
#endif

namespace larecomp::online {

inline int SendFlags() {
#ifdef MSG_NOSIGNAL
  return MSG_NOSIGNAL;
#else
  return 0;
#endif
}

template <typename Socket>
inline void NoSigpipe(Socket socket) {
#ifdef SO_NOSIGPIPE
  int enabled = 1;
  setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#else
  (void)socket;
#endif
}

}  // namespace larecomp::online

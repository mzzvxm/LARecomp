// A Discord IPC socket write whose peer has closed must report failure instead
// of ending the process with SIGPIPE. Linux and macOS use the Unix socket
// writer; the Windows helper uses named pipes and has no SIGPIPE.

#include <cstdio>
#include <csignal>

#include "rpc_write.h"

#if !defined(_WIN32)
#include <string>
#include <sys/socket.h>
#include <unistd.h>

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL %s\n", what);
  }
}

}  // namespace

int main() {
  std::signal(SIGPIPE, SIG_DFL);  // a send without the protection must kill the test
  int fds[2] = {-1, -1};
  Check(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "a Unix socket pair opens");
  if (fds[0] < 0) return 1;
  larecomp::online::NoSigpipe(fds[0]);
#ifdef SO_NOSIGPIPE
  int enabled = 0;
  socklen_t len = sizeof(enabled);
  Check(::getsockopt(fds[0], SOL_SOCKET, SO_NOSIGPIPE, &enabled, &len) == 0 && enabled != 0,
        "the socket has SO_NOSIGPIPE set");
#endif
  ::close(fds[1]);
  const std::string chunk(64 * 1024, 'x');
  bool failed = false;
  for (int i = 0; i < 1024 && !failed; ++i)
    failed = !larecomp::discord_rpc::WriteAllToSocket(fds[0], chunk.data(), chunk.size());
  Check(failed, "a write after the peer closed reports failure");
  ::close(fds[0]);
  std::printf("rpc_client_test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
#else
int main() {
  std::printf("rpc_client_test: Unix socket writer not used on Windows\n");
  return 0;
}
#endif

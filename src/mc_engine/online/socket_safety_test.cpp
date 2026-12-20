// Sends to a closed peer must report failure instead of raising SIGPIPE; run after
// cmake --build <build dir> --target larecomp_socket_safety_test.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "http_connections.h"
#include "rate_my_ride/rmr_net.h"
#include "socket_safety.h"
namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL %s\n", what);
  }
}
#if defined(_WIN32)
using socket_t = SOCKET;
constexpr socket_t kBadSocket = INVALID_SOCKET;
void CloseSocket(socket_t s) { closesocket(s); }
#else
using socket_t = int;
constexpr socket_t kBadSocket = -1;
  void CloseSocket(socket_t s) { close(s); }
#endif
// Accepts one loopback connection and closes it at once.
class ClosingListener {
 public:
  ClosingListener() {
    listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001);
    socklen_t len = sizeof(addr);
    if (listener_ == kBadSocket || bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(listener_, 1) != 0 || getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
      if (listener_ != kBadSocket) CloseSocket(listener_);
      listener_ = kBadSocket;
      return;
    }
    port_ = ntohs(addr.sin_port);
    thread_ = std::thread([this] {
      const socket_t accepted = accept(listener_, nullptr, nullptr);
      if (accepted != kBadSocket) CloseSocket(accepted);
      closed_.store(true);
    });
  }
  ~ClosingListener() {
    if (thread_.joinable()) thread_.join();
    if (listener_ != kBadSocket) CloseSocket(listener_);
  }
  ClosingListener(const ClosingListener&) = delete;
  ClosingListener& operator=(const ClosingListener&) = delete;
  bool ok() const { return listener_ != kBadSocket; }
  uint16_t port() const { return port_; }
  socket_t Connect() {
    socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBadSocket) return kBadSocket;
    larecomp::online::NoSigpipe(s);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001);
    addr.sin_port = htons(port_);
    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      CloseSocket(s);
      return kBadSocket;
    }
    while (!closed_.load()) std::this_thread::yield();
    return s;
  }
 private:
  socket_t listener_ = kBadSocket;
  uint16_t port_ = 0;
  std::thread thread_;
  std::atomic<bool> closed_{false};
};
void TestRawSendAfterClose() {
  ClosingListener listener;
  Check(listener.ok(), "listener opens on loopback");
  if (!listener.ok()) return;
  const socket_t client = listener.Connect();
  Check(client != kBadSocket, "client connects");
  if (client == kBadSocket) return;
#ifdef SO_NOSIGPIPE
  int enabled = 0;
  socklen_t len = sizeof(enabled);
  Check(getsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &enabled, &len) == 0 && enabled != 0,
        "the socket has SO_NOSIGPIPE set");
#endif
  const std::string chunk(64 * 1024, 'x');
  bool failed = false;
  for (int i = 0; i < 1024 && !failed; ++i)
    failed = static_cast<int>(
                 send(client, chunk.data(), static_cast<int>(chunk.size()), larecomp::online::SendFlags())) <= 0;
  Check(failed, "a send after the peer closed reports failure");
  CloseSocket(client);
}
void TestHttpSendAfterClose() {
  ClosingListener listener;
  Check(listener.ok(), "http listener opens on loopback");
  if (!listener.ok()) return;
  const socket_t client = listener.Connect();
  Check(client != kBadSocket, "http client connects");
  if (client == kBadSocket) return;
  const std::string body(4 * 1024 * 1024, 'x');
  const bool sent = larecomp::online::http::Send(
      client, body.data(), body.size(), larecomp::online::http::Clock::now() + std::chrono::seconds(5));
  Check(!sent, "http::Send reports failure after the peer closed");
  CloseSocket(client);
}
void TestRateMyRidePostAfterClose() {
  ClosingListener listener;
  Check(listener.ok(), "post listener opens on loopback");
  if (!listener.ok()) return;
  const std::vector<uint8_t> body(4 * 1024 * 1024, 'x');
  const rmr::net::PostResult result =
      rmr::net::Post("127.0.0.1", listener.port(), "/rmr/v1", body, 3000, 5000);
  Check(!result.sent && result.error == "send failed",
        "Rate My Ride Post reports a send failure after the peer closed");
}
}  // namespace
int main() {
#ifndef _WIN32
  std::signal(SIGPIPE, SIG_DFL);  // a send without the flag must end this test visibly
#else
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 2;
#endif
  TestRawSendAfterClose();
  TestHttpSendAfterClose();
  TestRateMyRidePostAfterClose();
#ifdef _WIN32
  WSACleanup();
#endif
  std::printf("socket_safety_test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}

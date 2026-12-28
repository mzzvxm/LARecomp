// Host test of the master server's contract: --data-dir, version, loopback
// /status, SIGTERM save and exit, and systemd socket activation. No game,
// no SDK and no real server: all sockets are on loopback.
//
//   cmake --build <build dir> --target larecomp_master_server_test
//   <build dir>/larecomp_master_server_test
//

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#define main larecomp_master_program_main
#include "master_server_main.cpp"
#undef main

#include "../server_status.h"
#include "../server_version.h"
#include "../test_log_capture.h"
#include "../test_host_env.h"
#include "identity_registry.h"

#ifndef LARECOMP_TEST_SERVER_VERSION
#error "server host tests need the expected version define from the build"
#endif

namespace fs = std::filesystem;
namespace id = larecomp::identity;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

constexpr socket_t kBad = static_cast<socket_t>(INVALID_SOCKET);

void CloseSock(socket_t s) {
  if (s == kBad) return;
#if defined(_WIN32)
  closesocket(s);
#else
  close(s);
#endif
}

bool SendAll(socket_t s, const std::string& data) {
  size_t sent = 0;
  while (sent < data.size()) {
#if defined(MSG_NOSIGNAL)
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    const int n = send(s, data.data() + sent, static_cast<int>(data.size() - sent), flags);
    if (n <= 0) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

socket_t OpenTcp(uint16_t port, uint32_t source = 0) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kBad) return kBad;
  if (source) {
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(source);
    if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
      CloseSock(s);
      return kBad;
    }
  }
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(0x7f000001);
  if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
    CloseSock(s);
    return kBad;
  }
  return s;
}

struct Reply {
  bool ok = false;
  int status = 0;
  std::string content_type;
  std::string body;
};

Reply HttpCall(uint16_t port, const std::string& method, const std::string& path,
               const std::string& body = {}, uint32_t source_ipv4 = 0) {
  Reply reply;
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kBad) return reply;
  if (source_ipv4 != 0) {
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(source_ipv4);
    if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
      CloseSock(s);
      return reply;
    }
  }
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(0x7f000001);
  if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
    CloseSock(s);
    return reply;
  }
  std::string request = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n";
  if (!body.empty() || method == "POST") {
    request += "Content-Type: application/octet-stream\r\nContent-Length: " +
               std::to_string(body.size()) + "\r\n";
  }
  request += "\r\n";
  request += body;
  if (!SendAll(s, request)) {
    CloseSock(s);
    return reply;
  }
  std::string raw;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(
        deadline - std::chrono::steady_clock::now());
    if (remaining.count() <= 0) break;
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    timeval tv{};
    tv.tv_sec = static_cast<decltype(tv.tv_sec)>(remaining.count() / 1000000);
    tv.tv_usec = static_cast<decltype(tv.tv_usec)>(remaining.count() % 1000000);
    if (select(static_cast<int>(s) + 1, &rd, nullptr, nullptr, &tv) <= 0) break;
    char buf[4096];
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    raw.append(buf, static_cast<size_t>(n));
  }
  CloseSock(s);
  const size_t head_end = raw.find("\r\n\r\n");
  if (head_end == std::string::npos) return reply;
  const std::string head = raw.substr(0, head_end);
  reply.body = raw.substr(head_end + 4);
  const size_t sp = head.find(' ');
  if (sp != std::string::npos) reply.status = std::atoi(head.c_str() + sp + 1);
  reply.ok = reply.status > 0;
  const std::string lower_head = head;
  const size_t ct = lower_head.find("Content-Type: ");
  if (ct != std::string::npos) {
    const size_t end = lower_head.find("\r\n", ct);
    reply.content_type = lower_head.substr(ct + 14, end == std::string::npos ? end : end - ct - 14);
  }
  return reply;
}

int HeaderOnlyStatus(uint16_t port, const std::string& method, const std::string& path,
                     size_t content_length) {
  socket_t s = OpenTcp(port);
  if (s == kBad) return 0;
  const std::string head = method + " " + path +
                           " HTTP/1.1\r\nHost: localhost\r\nContent-Length: " +
                           std::to_string(content_length) + "\r\n\r\n";
  if (!SendAll(s, head)) {
    CloseSock(s);
    return 0;
  }
  std::string raw;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (raw.find("\r\n\r\n") == std::string::npos &&
         std::chrono::steady_clock::now() < deadline) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    timeval tv{0, 100000};
    if (select(static_cast<int>(s) + 1, &rd, nullptr, nullptr, &tv) <= 0) continue;
    char buf[512];
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    raw.append(buf, static_cast<size_t>(n));
  }
  CloseSock(s);
  const size_t sp = raw.find(' ');
  return sp == std::string::npos ? 0 : std::atoi(raw.c_str() + sp + 1);
}

bool WaitFor(const std::atomic<int>& result, uint16_t port, const std::string& path,
             Reply* out = nullptr, int seconds = 8) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (std::chrono::steady_clock::now() < deadline && result.load() == -1) {
    Reply reply = HttpCall(port, "GET", path);
    if (reply.ok) {
      if (out) *out = reply;
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  if (out && result.load() != -1) *out = HttpCall(port, "GET", path);
  return false;
}

bool WaitExit(const std::atomic<int>& result, int seconds = 10) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (std::chrono::steady_clock::now() < deadline && result.load() == -1)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  return result.load() != -1;
}

void StopIfStillRunning(const std::atomic<int>& result) {
  if (result.load() == -1) {
    std::raise(SIGTERM);
    WaitExit(result, 5);
  }
}

void ResetMaster() {
  g_lookup = nullptr;
  g_stop = false;
  g_accept_announce_from = 0;
  std::lock_guard<std::mutex> lk(g_mtx);
  g_listed.clear();
  g_pending.clear();
  g_to_resolve.clear();
  g_pending_by_dest.clear();
  g_resolving.clear();
}

socket_t BindLoopbackUdp(uint16_t* port_out) {
  socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == kBad) return kBad;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7f000001);
  if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
    CloseSock(s);
    return kBad;
  }
  socklen_t len = sizeof(a);
  if (getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
    CloseSock(s);
    return kBad;
  }
  if (port_out) *port_out = ntohs(a.sin_port);
  return s;
}

bool SendAnnounce(socket_t sender, uint16_t master_port, uint16_t public_port) {
  br::AnnounceMsg msg{};
  msg.hdr.magic = br::kMagic;
  msg.hdr.version = br::kVersion;
  msg.hdr.type = br::kAnnounce;
  msg.public_port = public_port;
  const char* host = "127.0.0.1";
  std::strncpy(msg.public_host, host, sizeof(msg.public_host) - 1);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(master_port);
  a.sin_addr.s_addr = htonl(0x7f000001);
  return sendto(sender, reinterpret_cast<const char*>(&msg), static_cast<int>(sizeof(msg)), 0,
                reinterpret_cast<sockaddr*>(&a), sizeof(a)) == static_cast<int>(sizeof(msg));
}

bool SendAnnounceFull(socket_t sender, uint16_t master_port, const char* host,
                      uint16_t public_port, uint8_t secret_byte) {
  br::AnnounceMsg msg{};
  msg.hdr.magic = br::kMagic;
  msg.hdr.version = br::kVersion;
  msg.hdr.type = br::kAnnounce;
  msg.public_port = public_port;
  std::memset(msg.secret, secret_byte, sizeof(msg.secret));
  std::strncpy(msg.public_host, host, sizeof(msg.public_host) - 1);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(master_port);
  a.sin_addr.s_addr = htonl(0x7f000001);
  return sendto(sender, reinterpret_cast<const char*>(&msg), static_cast<int>(sizeof(msg)), 0,
                reinterpret_cast<sockaddr*>(&a), sizeof(a)) == static_cast<int>(sizeof(msg));
}

// Waits for a details query on `target`; returns its token, or 0 on timeout.
uint32_t WaitDetailsToken(socket_t target, int ms) {
  fd_set rd;
  FD_ZERO(&rd);
  FD_SET(target, &rd);
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  if (select(static_cast<int>(target) + 1, &rd, nullptr, nullptr, &tv) <= 0) return 0;
  char buf[2048];
  sockaddr_in from{};
  socklen_t from_len = sizeof(from);
  const int n = recvfrom(target, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &from_len);
  if (n < static_cast<int>(sizeof(br::DetailsMsg))) return 0;
  const auto* msg = reinterpret_cast<const br::DetailsMsg*>(buf);
  if (msg->hdr.magic != br::kMagic || msg->hdr.type != br::kDetailsQuery) return 0;
  return msg->token;
}

void AnswerDetails(socket_t target, uint16_t master_port, uint32_t token, uint8_t secret_byte,
                   const char* name) {
  br::DetailsMsg ans{};
  ans.hdr.magic = br::kMagic;
  ans.hdr.version = br::kVersion;
  ans.hdr.type = br::kDetails;
  ans.token = token;
  uint8_t secret[16];
  std::memset(secret, secret_byte, sizeof(secret));
  ans.proof = br::ListingProof(secret, token);
  std::strncpy(ans.name, name, sizeof(ans.name) - 1);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(master_port);
  a.sin_addr.s_addr = htonl(0x7f000001);
  sendto(target, reinterpret_cast<const char*>(&ans), static_cast<int>(sizeof(ans)), 0,
         reinterpret_cast<sockaddr*>(&a), sizeof(a));
}

size_t ListedCount() {
  std::lock_guard<std::mutex> lk(g_mtx);
  return g_listed.size();
}

bool WaitListed(size_t n, int ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (ListedCount() >= n) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return ListedCount() >= n;
}

bool WaitDetailsQuery(socket_t target, int ms) {
  fd_set rd;
  FD_ZERO(&rd);
  FD_SET(target, &rd);
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  if (select(static_cast<int>(target) + 1, &rd, nullptr, nullptr, &tv) <= 0) return false;
  char buf[2048];
  sockaddr_in from{};
  socklen_t from_len = sizeof(from);
  const int n = recvfrom(target, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &from_len);
  if (n < static_cast<int>(sizeof(br::Header))) return false;
  const auto* hdr = reinterpret_cast<const br::Header*>(buf);
  return hdr->magic == br::kMagic && hdr->version == br::kVersion && hdr->type == br::kDetailsQuery;
}

uint16_t FreePortForBoth() {
  int last_wsa = 0;
  int last_errno = 0;
  auto note_error = [&] {
#if defined(_WIN32)
    last_wsa = WSAGetLastError();
#endif
    last_errno = errno;
  };
  // Pick random ports in the dynamic range so a sequential ephemeral port
  // cursor cannot sit inside a TCP- or UDP-only exclusion block, and hold
  // the UDP bind while TCP is tried on the same port.
  std::mt19937 rng(static_cast<uint32_t>(
      std::chrono::steady_clock::now().time_since_epoch().count()));
  std::uniform_int_distribution<int> pick(20000, 45000);
  for (int attempt = 0; attempt < 50; ++attempt) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001);
    addr.sin_port = htons(static_cast<uint16_t>(pick(rng)));
    socket_t udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp == kBad) {
      note_error();
      continue;
    }
    if (bind(udp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      note_error();
      CloseSock(udp);
      continue;
    }
    socket_t tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (tcp == kBad) {
      note_error();
      CloseSock(udp);
      continue;
    }
    const bool ok = bind(tcp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    if (!ok) note_error();
    CloseSock(tcp);
    CloseSock(udp);
    if (ok) return ntohs(addr.sin_port);
  }
  std::fprintf(stderr, "FreePortForBoth failed after 50 attempts (last WSA error %d, errno %d)\n",
               last_wsa, last_errno);
  return 0;
}

struct BoundPair {
  socket_t tcp = kBad;
  socket_t udp = kBad;
  uint16_t port = 0;
};

BoundPair BindLoopbackTcpUdpPair(int backlog, uint16_t avoid = 0) {
  int last_wsa = 0;
  int last_errno = 0;
  auto note_error = [&] {
#if defined(_WIN32)
    last_wsa = WSAGetLastError();
#endif
    last_errno = errno;
  };
  std::mt19937 rng(static_cast<uint32_t>(
      std::chrono::steady_clock::now().time_since_epoch().count()));
  std::uniform_int_distribution<int> pick(20000, 45000);
  for (int attempt = 0; attempt < 50; ++attempt) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001);
    addr.sin_port = htons(static_cast<uint16_t>(pick(rng)));
    if (avoid != 0 && ntohs(addr.sin_port) == avoid) continue;
    socket_t tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (tcp == kBad) {
      note_error();
      continue;
    }
    if (bind(tcp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(tcp, backlog) != 0) {
      note_error();
      CloseSock(tcp);
      continue;
    }
    socket_t udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp != kBad) {
      if (bind(udp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        socklen_t len = sizeof(addr);
        if (getsockname(tcp, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
          const uint16_t port = ntohs(addr.sin_port);
          if (port != 0 && port != avoid) return BoundPair{tcp, udp, port};
        }
      }
      note_error();
      CloseSock(udp);
    } else {
      note_error();
    }
    CloseSock(tcp);
  }
  std::fprintf(stderr, "BindLoopbackTcpUdpPair failed after 50 attempts (last WSA error %d, errno %d)\n",
               last_wsa, last_errno);
  return {};
}

bool InstallSocketAt(int fd_number, socket_t s) {
  if (s == kBad) return false;
#if defined(_WIN32)
  const int crt = _open_osfhandle(static_cast<intptr_t>(s), _O_RDWR | _O_BINARY);
  if (crt < 0) return false;
  if (crt != fd_number) {
    const bool ok = _dup2(crt, fd_number) == 0;
    _close(crt);
    return ok;
  }
  return true;
#else
  if (s == fd_number) return true;
  if (dup2(s, fd_number) < 0) return false;
  close(s);
  return true;
#endif
}

void CloseInheritedFd(int fd_number) {
#if defined(_WIN32)
  _close(fd_number);
#else
  close(fd_number);
#endif
}

socket_t MakeIpv6Listener(bool* unavailable = nullptr) {
  socket_t s = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
  if (s == kBad) {
#if defined(_WIN32)
    const int error = WSAGetLastError();
    if (unavailable && (error == WSAEAFNOSUPPORT || error == WSAEADDRNOTAVAIL)) *unavailable = true;
#else
    if (unavailable && (errno == EAFNOSUPPORT || errno == EADDRNOTAVAIL)) *unavailable = true;
#endif
    return kBad;
  }
  sockaddr_in6 a6{};
  a6.sin6_family = AF_INET6;
  a6.sin6_addr.s6_addr[15] = 1;  // ::1
  if (bind(s, reinterpret_cast<sockaddr*>(&a6), sizeof(a6)) != 0) {
#if defined(_WIN32)
    const int error = WSAGetLastError();
    if (unavailable && (error == WSAEAFNOSUPPORT || error == WSAEADDRNOTAVAIL)) *unavailable = true;
#else
    if (unavailable && (errno == EAFNOSUPPORT || errno == EADDRNOTAVAIL)) *unavailable = true;
#endif
    CloseSock(s);
    return kBad;
  }
  if (listen(s, 16) != 0) {
    CloseSock(s);
    return kBad;
  }
  return s;
}

socket_t MakeIpv4Listener(uint16_t* port_out) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kBad) return kBad;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7f000001);
  if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 16) != 0) {
    CloseSock(s);
    return kBad;
  }
  socklen_t len = sizeof(a);
  if (getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
    CloseSock(s);
    return kBad;
  }
  if (port_out) *port_out = ntohs(a.sin_port);
  return s;
}

void SetEnv(const char* name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

void ClearEnv(const char* name) {
#if defined(_WIN32)
  _putenv_s(name, "");
#else
  unsetenv(name);
#endif
}

std::string ReadAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string ClaimRequest(const id::KeyPair& key, const std::string& nick) {
  const int64_t now = id::NowUnix();
  const std::string pub = id::ToHex(key.pub, 32);
  const std::string salt = "0123456789ABCDEF";
  uint8_t sig[64];
  id::Sign(sig, key, id::RequestMessage("claim", nick, pub, now, salt, ""));
  return "op=claim\nnick=" + nick + "\npubkey=" + pub + "\ntime=" + std::to_string(now) +
         "\nsalt=" + salt + "\nsig=" + id::ToHex(sig, sizeof(sig)) + "\n";
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(_WIN32)
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  struct Watchdog {
    std::atomic<bool> finished{false};
  };
  auto state = std::make_shared<Watchdog>();
  std::thread watchdog([state] {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    while (!state->finished.load() && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!state->finished.load()) {
      std::fprintf(stderr, "FAIL: master server test timed out\n");
      std::fflush(stderr);
      std::_Exit(1);
    }
  });
  watchdog.detach();

  const fs::path root = fs::temp_directory_path() /
      ("larecomp_master_server_test_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);

  // --data-dir, version, /status, identity storage and SIGTERM.
  const uint16_t port = FreePortForBoth();
  Check(port != 0, "found a loopback port free for TCP and UDP");
  if (port == 0) return 1;
  const fs::path data_dir = root / "master-data";
  std::string port_text = std::to_string(port);
  std::string bind_text = "127.0.0.1";
  std::string data_text = data_dir.string();
  std::string limit_text = "1";
  char exe_name[] = "larecomp_master_server";
  char port_flag[] = "--port", bind_flag[] = "--bind", data_flag[] = "--data-dir";
  char limit_flag[] = "--registrations-per-ip-per-day";
  char zero_flag[] = "--registrations-per-day=0";
  char* args[] = {exe_name, port_flag, port_text.data(), bind_flag, bind_text.data(),
                  data_flag, data_text.data(), limit_flag, limit_text.data(), zero_flag};
  std::atomic<int> result{-1};
  g_stop = false;
  std::thread server([&] { result = larecomp_master_program_main(10, args); });

  Reply status;
  const bool ready = WaitFor(result, port, "/status", &status);
  Check(ready && status.status == 200, "master answers GET /status on loopback");
  Check(status.content_type.find("application/json") != std::string::npos,
        "master /status is JSON");
  Check(status.body.find("\"service\":\"master\"") != std::string::npos,
        "master /status names its service");
  Check(std::string(LARECOMP_TEST_SERVER_VERSION).size() > 0 &&
            status.body.find("\"version\":\"" +
                             std::string(LARECOMP_TEST_SERVER_VERSION) + "\"") != std::string::npos,
        "master /status reports the compiled-in version");
  Check(status.body.find("\"started\":") != std::string::npos &&
            status.body.find("\"pid\":" +
                             std::to_string(larecomp::online::CurrentProcessId())) != std::string::npos,
        "master /status reports started and pid");
  Check(status.body.find("\"servers\":0") != std::string::npos &&
            status.body.find("\"nicks\":0") != std::string::npos,
        "master /status reports its service fields");

  Check(fs::exists(data_dir / "identity_master.key") &&
            fs::exists(data_dir / "identity_master.key.bak"),
        "master creates its key files under --data-dir");

  uint8_t seed[32] = {7};
  const id::KeyPair player = id::KeyPairFromSeed(seed);
  const Reply claim = HttpCall(port, "POST", id::kMasterPath, ClaimRequest(player, "Driver"));
  Check(claim.status == 200 && claim.body.find("status=ok\n") != std::string::npos,
        "master accepts a claim through its loopback listener");
  Check(fs::exists(data_dir / "identity.sqlite3") && !fs::exists(data_dir / "identity_db.txt"),
        "identity.sqlite3 is written under --data-dir, and no text file beside it");
  const Reply status_after_claim = HttpCall(port, "GET", "/status");
  Check(status_after_claim.body.find("\"nicks\":1") != std::string::npos,
        "/status reports the registered nick count");
  {
    socket_t oversize = OpenTcp(port);
    const std::string head = "POST " + std::string(id::kMasterPath) +
                             " HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4097\r\n\r\n";
    const bool sent = oversize != kBad && SendAll(oversize, head);
    const Reply reply = sent ? [&] {
      Reply r;
      std::string raw;
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (std::chrono::steady_clock::now() < deadline) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(oversize, &rd);
        timeval tv{0, 100000};
        if (select(static_cast<int>(oversize) + 1, &rd, nullptr, nullptr, &tv) <= 0) continue;
        char buf[512];
        const int n = recv(oversize, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
        if (raw.find("\r\n\r\n") != std::string::npos) break;
      }
      const size_t sp = raw.find(' ');
      if (sp != std::string::npos) { r.status = std::atoi(raw.c_str() + sp + 1); r.ok = r.status > 0; }
      return r;
    }() : Reply{};
    Check(sent && reply.status == 413, "master rejects a body above its identity request cap");
    if (oversize != kBad) CloseSock(oversize);
  }
  Check(HeaderOnlyStatus(port, "POST", "/servers", 257) == 413 &&
            HeaderOnlyStatus(port, "GET", "/servers", 257) == 413,
        "master rejects a /servers body above its route cap with 413 before reading it");
  Check(HttpCall(port, "POST", "/servers", "x").status == 200,
        "master still answers a small /servers body");
  const bool loopback2 = SecondLoopbackAvailable();
  if (loopback2) {
    const Reply status_second_loopback = HttpCall(port, "GET", "/status", {}, 0x7f000002);
    Check(status_second_loopback.status == 200 &&
              status_second_loopback.body.find("\"service\":\"master\"") != std::string::npos,
          "/status answers a real second loopback address");
  } else {
    SkipSecondLoopback("/status answers a real second loopback address");
  }
  uint8_t seed2[32] = {8};
  const id::KeyPair second_player = id::KeyPairFromSeed(seed2);
  const Reply second_claim = HttpCall(port, "POST", id::kMasterPath, ClaimRequest(second_player, "Second"));
  Check(second_claim.status == 200 && second_claim.body.find("status=rate_limited\n") != std::string::npos,
        "--registrations-per-ip-per-day limits a second new nick from the same IP");
  if (loopback2) {
    uint8_t seed3[32] = {9};
    const id::KeyPair third_player = id::KeyPairFromSeed(seed3);
    const Reply third_claim =
        HttpCall(port, "POST", id::kMasterPath, ClaimRequest(third_player, "Third"), 0x7f000002);
    Check(third_claim.status == 200 && third_claim.body.find("status=ok\n") != std::string::npos,
          "--registrations-per-day=0 allows more than one new nick across addresses");
  } else {
    SkipSecondLoopback("--registrations-per-day=0 allows more than one new nick across addresses");
  }

  socket_t trickle = OpenTcp(port);
  Check(trickle != kBad &&
            SendAll(trickle, "POST " + std::string(id::kMasterPath) +
                                 " HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1024\r\n\r\nx"),
        "opened a trickling upload before SIGTERM");
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  bool trickle_answered = false;
  if (trickle != kBad) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(trickle, &rd);
    timeval tv{0, 50000};
    trickle_answered = select(static_cast<int>(trickle) + 1, &rd, nullptr, nullptr, &tv) > 0;
  }
  Check(trickle != kBad && !trickle_answered,
        "the partial upload is still in flight when SIGTERM arrives");

  // /status refuses a non-loopback peer.
  const fs::path fake_dir = root / "fake-registry";
  fs::create_directories(fake_dir);
  auto fake_one = std::make_unique<id::Registry>();
  id::Registry& fake_registry = *fake_one;
  id::RegistryConfig fake_config;
  fake_config.dir = fake_dir.string() + "/";
  std::string error;
  Check(fake_registry.Open(fake_config, &error), "open a separate registry for handler checks");
  const std::string fake_pub = id::ToHex(fake_registry.public_key(), 32);
  rmr::net::HttpRequest fake_req;
  fake_req.method = "GET";
  fake_req.path = "/status";
  fake_req.peer = "198.51.100.7:4444";
  rmr::net::HttpResponse fake_res;
  HandleMasterHttp(fake_req, fake_res, fake_registry, fake_pub, 1234);
  Check(fake_res.status == 404, "/status refuses a non-loopback peer with 404");
  fake_req.peer = "127.0.0.1:4444";
  fake_res = rmr::net::HttpResponse{};
  HandleMasterHttp(fake_req, fake_res, fake_registry, fake_pub, 1234);
  const std::string fake_body(fake_res.body.begin(), fake_res.body.end());
  Check(fake_res.status == 200 && fake_body.find("\"started\":1234") != std::string::npos &&
            fake_body.find("\"nicks\":0") != std::string::npos,
        "/status answers a loopback peer from the handler");
  Check(larecomp::online::IsLoopbackPeer("127.0.0.2:99") &&
            !larecomp::online::IsLoopbackPeer("203.0.113.9:99"),
        "loopback detection covers 127.0.0.0/8 and rejects other addresses");

  // SIGTERM stops the server, saves (already durable) and exits 0.
  const auto stop_started = std::chrono::steady_clock::now();
  if (result.load() == -1) std::raise(SIGTERM);
  const bool stopped = WaitExit(result, 5);
  const auto stop_elapsed = std::chrono::steady_clock::now() - stop_started;
  bool trickle_closed = false;
  if (trickle != kBad) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    for (;;) {
      const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(
          deadline - std::chrono::steady_clock::now());
      if (remaining.count() <= 0) break;
      fd_set rd;
      FD_ZERO(&rd);
      FD_SET(trickle, &rd);
      timeval tv{};
      tv.tv_sec = static_cast<decltype(tv.tv_sec)>(remaining.count() / 1000000);
      tv.tv_usec = static_cast<decltype(tv.tv_usec)>(remaining.count() % 1000000);
      if (select(static_cast<int>(trickle) + 1, &rd, nullptr, nullptr, &tv) <= 0) break;
      char byte = 0;
      const int n = recv(trickle, &byte, 1, 0);
      if (n <= 0) {
        trickle_closed = n == 0 ||
#if defined(_WIN32)
                         WSAGetLastError() != 0;
#else
                         errno != 0;
#endif
        break;
      }
    }
  }
  if (trickle != kBad) CloseSock(trickle);
  server.join();
  Check(stopped, "master exits on SIGTERM");
  Check(result.load() == 0, "master exits 0 on SIGTERM");
  Check(stopped && stop_elapsed < std::chrono::seconds(5),
        "master stops and saves within 5 s while an upload trickles");
  Check(trickle_closed, "the stop closes the partial upload socket");
  Check(!HttpCall(port, "GET", "/status").ok, "master stops listening after SIGTERM");
  Check(fs::exists(data_dir / "identity.sqlite3") && !fs::exists(data_dir / "identity.sqlite3-wal"),
        "SIGTERM leaves the registry whole in one file");
  {
    id::Registry reopened;
    id::RegistryConfig reopen_config;
    reopen_config.dir = data_dir.string() + "/";
    const size_t expected_nicks = loopback2 ? 2 : 1;
    Check(reopened.Open(reopen_config, &error) && reopened.size() == expected_nicks &&
              reopened.Lookup("Driver").found && (!loopback2 || reopened.Lookup("Third").found),
          "claim survives a master restart");
  }

  // --accept-announce-from ignores other sources and accepts the named relay IP.
  struct AllowCase {
    const char* allowed;
    bool expect_probe;
    const char* label;
  };
  const AllowCase allow_cases[] = {
      {nullptr, true, "master accepts an announce without an allowlist"},
      {"127.0.0.2", false, "--accept-announce-from rejects an announce from another IP"},
      {"127.0.0.1", true, "--accept-announce-from accepts the named relay IP"},
  };
  for (const AllowCase& allow : allow_cases) {
    ResetMaster();
    const uint16_t allow_port = FreePortForBoth();
    Check(allow_port != 0, "found a loopback port for the announce allowlist check");
    if (allow_port == 0) continue;
    const std::string case_name = allow.allowed ? allow.allowed : "default";
    const fs::path allow_dir = root / ("master-allow-" + case_name);
    std::vector<std::string> allow_args = {
        "larecomp_master_server", "--port", std::to_string(allow_port),
        "--bind", "127.0.0.1", "--data-dir", allow_dir.string()};
    if (allow.allowed) {
      allow_args.push_back("--accept-announce-from");
      allow_args.push_back(allow.allowed);
    }
    std::vector<char*> allow_argv;
    for (auto& s : allow_args) allow_argv.push_back(s.data());
    std::atomic<int> allow_result{-1};
    std::thread allow_server([&] {
      allow_result = larecomp_master_program_main(static_cast<int>(allow_argv.size()), allow_argv.data());
    });
    Reply allow_status;
    const bool allow_ready = WaitFor(allow_result, allow_port, "/status", &allow_status);
    Check(allow_ready && allow_status.status == 200, "master with announce allowlist starts");
    uint16_t target_port = 0;
    socket_t target = BindLoopbackUdp(&target_port);
    socket_t sender = BindLoopbackUdp(nullptr);
    Check(target != kBad && sender != kBad && target_port != 0, "bound UDP endpoints for announce check");
    bool got_probe = false;
    if (target != kBad && sender != kBad) {
      const bool sent = SendAnnounce(sender, allow_port, target_port);
      Check(sent, "sent an announce from 127.0.0.1");
      got_probe = WaitDetailsQuery(target, allow.expect_probe ? 1500 : 700);
    }
    Check(got_probe == allow.expect_probe, allow.label);
    if (allow_result.load() == -1) std::raise(SIGTERM);
    Check(WaitExit(allow_result), "master with announce allowlist exits on SIGTERM");
    allow_server.join();
    Check(allow_result.load() == 0, "master with announce allowlist exits 0");
    CloseSock(target);
    CloseSock(sender);
    fs::remove_all(allow_dir);
  }

  // Announce handling: a flood from the relay's source address does not delist it, a host
  // name that never resolves does not hold up a numeric one, and one destination cannot
  // own the probe table.
  {
    ResetMaster();
    const uint16_t port = FreePortForBoth();
    Check(port != 0, "found a loopback port for the announce budget check");
    const fs::path dir = root / "master-announce-budget";
    uint16_t relay_port = 0;
    socket_t relay = BindLoopbackUdp(&relay_port);
    fs::create_directories(dir);
    std::ofstream(dir / "master_hidden_relays.txt") << "127.0.0.1:" << relay_port << "\n";
    std::vector<std::string> args = {"larecomp_master_server", "--port", std::to_string(port),
                                     "--bind", "127.0.0.1", "--data-dir", dir.string()};
    std::vector<char*> argv;
    for (auto& s : args) argv.push_back(s.data());
    std::atomic<int> result{-1};
    std::thread server([&] {
      result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data());
    });
    Reply status;
    Check(WaitFor(result, port, "/status", &status) && status.status == 200,
          "master for the announce budget check starts");
    socket_t sender = BindLoopbackUdp(nullptr);
    Check(relay != kBad && sender != kBad, "bound UDP endpoints for the announce budget check");
    if (relay != kBad && sender != kBad) {
      // The relay lists itself.
      SendAnnounceFull(sender, port, "127.0.0.1", relay_port, 0x11);
      const uint32_t token = WaitDetailsToken(relay, 1500);
      Check(token != 0, "first announce is probed");
      AnswerDetails(relay, port, token, 0x11, "budget relay");
      Check(WaitListed(1, 1500), "relay is listed after its proof");
      const auto list = HttpCall(port, "GET", "/servers");
      Check(list.status == 200 && list.body.empty(), "saved hidden relay stays hidden without the panel");
      Check(HttpCall(port, "GET", "/").body.find("0 relay(s) listed") != std::string::npos,
            "the public count omits hidden relays");
      Check(HttpCall(port, "GET", "/status").body.find("\"servers\":0") != std::string::npos,
            "the status count omits hidden relays");
      // A flood from the same source address, none of it with the relay's secret.
      for (int i = 0; i < 200; ++i) SendAnnounceFull(sender, port, "127.0.0.1", 9, 0x22);
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      // The relay's next announce is still taken.
      while (WaitDetailsToken(relay, 50) != 0) {
      }
      SendAnnounceFull(sender, port, "127.0.0.1", relay_port, 0x11);
      Check(WaitDetailsToken(relay, 1500) != 0,
            "announce with the listed secret is probed after a flood from its address");
    }
    if (result.load() == -1) std::raise(SIGTERM);
    Check(WaitExit(result), "master for the announce budget check exits on SIGTERM");
    server.join();
    CloseSock(relay);
    CloseSock(sender);
    fs::remove_all(dir);
  }
  {
    ResetMaster();
    g_lookup = [](const char* host, const char* service, const addrinfo* hints, addrinfo** res) {
      if (std::string(host) == "failed.example") {
        std::this_thread::sleep_for(std::chrono::milliseconds(3300));
        return int(EAI_FAIL);
      }
      if (std::string(host) == "slow.example")
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
      return getaddrinfo("127.0.0.1", service, hints, res);
    };
    const uint16_t port = FreePortForBoth();
    const fs::path dir = root / "master-shared-address";
    std::vector<std::string> args = {"larecomp_master_server", "--port", std::to_string(port),
                                     "--bind", "127.0.0.1", "--data-dir", dir.string()};
    std::vector<char*> argv;
    for (auto& s : args) argv.push_back(s.data());
    std::atomic<int> result{-1};
    std::thread server([&] {
      result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data());
    });
    Reply status;
    Check(WaitFor(result, port, "/status", &status) && status.status == 200,
          "master for the shared address check starts");
    uint16_t relay_port = 0;
    socket_t relay = BindLoopbackUdp(&relay_port);
    socket_t sender = BindLoopbackUdp(nullptr);
    uint16_t other_port = 0;
    socket_t other = BindLoopbackUdp(&other_port);
    Check(relay != kBad && other != kBad && sender != kBad, "bound two relays on one address");
    for (int pass = 0; pass < 2; ++pass) {
      SendAnnounceFull(sender, port, "slow.example", relay_port, 0x11);
      SendAnnounceFull(sender, port, "fast.example", other_port, 0x22);
      const auto slow = WaitDetailsToken(relay, 1500);
      const auto fast = WaitDetailsToken(other, 1500);
      Check(slow && fast, "both names are probed");
      AnswerDetails(relay, port, slow, 0x11, "first");
      AnswerDetails(other, port, fast, 0x22, "second");
      auto verified = [] {
        std::lock_guard<std::mutex> lk(g_mtx);
        return g_listed.size() == 2 && g_listed.begin()->second.resolved_ms &&
               g_listed.rbegin()->second.resolved_ms;
      };
      for (int i = 0; i < 150 && !verified(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      Check(verified(), "both listings verified after proof");
      std::lock_guard<std::mutex> lk(g_mtx);
      for (auto& kv : g_listed) kv.second.resolved_ms = 0;  // renew after cache expiry
    }
    const auto key = "next.example:" + std::to_string(other_port);
    for (int pass = 0; pass < 2; ++pass) {
      SendAnnounceFull(sender, port, "failed.example", relay_port, 0x33);
      SendAnnounceFull(sender, port, "next.example", other_port, 0x44);
      const auto token = WaitDetailsToken(other, 5000);
      Check(token != 0, "a failed lookup leaves the next name eligible after three seconds");
      if (!token) break;
      AnswerDetails(other, port, token, 0x44, "next");
      auto verified = [&] {
        std::lock_guard<std::mutex> lk(g_mtx);
        auto it = g_listed.find(key);
        return it != g_listed.end() && it->second.resolved_ms;
      };
      for (int i = 0; i < 150 && !verified(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      Check(verified(), "the next relay lists and renews after a failed lookup");
      std::lock_guard<std::mutex> lk(g_mtx);
      if (auto it = g_listed.find(key); it != g_listed.end()) it->second.resolved_ms = 0;
    }
    CloseSock(other);
    if (result.load() == -1) std::raise(SIGTERM);
    Check(WaitExit(result), "master for the shared address check exits on SIGTERM");
    server.join();
    g_lookup = nullptr;
    CloseSock(relay);
    CloseSock(sender);
    fs::remove_all(dir);
  }
  {
    ResetMaster();
    std::atomic<int> lookups{0};
    g_lookup = [&](const char*, const char*, const addrinfo*, addrinfo**) {
      ++lookups;
      std::this_thread::sleep_for(std::chrono::milliseconds(2500));
      return EAI_FAIL;
    };
    const uint16_t port = FreePortForBoth();
    const fs::path dir = root / "master-resolver-stall";
    std::vector<std::string> args = {"larecomp_master_server", "--port", std::to_string(port),
                                     "--bind", "127.0.0.1", "--data-dir", dir.string()};
    std::vector<char*> argv;
    for (auto& s : args) argv.push_back(s.data());
    std::atomic<int> result{-1};
    std::thread server([&] {
      result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data());
    });
    Reply status;
    Check(WaitFor(result, port, "/status", &status) && status.status == 200,
          "master for the resolver stall check starts");
    uint16_t relay_port = 0;
    socket_t relay = BindLoopbackUdp(&relay_port);
    socket_t sender = BindLoopbackUdp(nullptr);
    if (relay != kBad && sender != kBad) {
      // Host names whose lookup takes 2.5 s each, then a relay announcing a numeric address.
      for (int i = 0; i < 12; ++i)
        SendAnnounceFull(sender, port, ("slow" + std::to_string(i) + ".example").c_str(), 31000, 0x33);
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      SendAnnounceFull(sender, port, "127.0.0.1", relay_port, 0x44);
      Check(WaitDetailsToken(relay, 1000) != 0,
            "a numeric announce is probed while host name lookups are stalled");
      Check(lookups.load() <= 1, "one announcing source has one lookup running at a time");
    }
    if (result.load() == -1) std::raise(SIGTERM);
    Check(WaitExit(result), "master for the resolver stall check exits on SIGTERM");
    server.join();
    g_lookup = nullptr;
    CloseSock(relay);
    CloseSock(sender);
    fs::remove_all(dir);
  }
  {
    ResetMaster();
    const uint16_t port = FreePortForBoth();
    const fs::path dir = root / "master-pending-cap";
    std::vector<std::string> args = {"larecomp_master_server", "--port", std::to_string(port),
                                     "--bind", "127.0.0.1", "--data-dir", dir.string()};
    std::vector<char*> argv;
    for (auto& s : args) argv.push_back(s.data());
    std::atomic<int> result{-1};
    std::thread server([&] {
      result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data());
    });
    Reply status;
    Check(WaitFor(result, port, "/status", &status) && status.status == 200,
          "master for the probe table check starts");
    socket_t sender = BindLoopbackUdp(nullptr);
    if (sender != kBad) {
      // 40 announces that all name one destination address, none answered.
      for (uint16_t i = 0; i < 40; ++i) SendAnnounceFull(sender, port, "127.0.0.1", 40000 + i, 0x55);
      std::this_thread::sleep_for(std::chrono::milliseconds(400));
      size_t pending = 0;
      {
        std::lock_guard<std::mutex> lk(g_mtx);
        pending = g_pending.size();
      }
      Check(pending > 0 && pending <= 16, "probes in flight to one destination are capped");
    }
    if (result.load() == -1) std::raise(SIGTERM);
    Check(WaitExit(result), "master for the probe table check exits on SIGTERM");
    server.join();
    CloseSock(sender);
    fs::remove_all(dir);
  }

#if defined(__APPLE__)
  for (const char* name : {
           "bound the sockets the server will inherit",
           "occupied a different port for the bind-fallback check",
           "installed inherited sockets at descriptors 3 and 4",
           "master serves on the passed listening socket instead of binding --port",
           "master is still running while serving the inherited socket",
           "socket-activated master exits on SIGTERM",
           "socket-activated master exits 0 on SIGTERM",
           "socket-activated master logs that its sockets were inherited",
           "socket-activated master uses --data-dir",
           "created a UDP socket for the activation check",
           "installed IPv6 and UDP fds",
           "master refuses an inherited IPv6 socket with exit 1",
           "socket activation unsets LISTEN_PID, LISTEN_FDS and LISTEN_FDNAMES",
           "bound a non-listening TCP socket and a UDP socket",
           "installed the non-listening and UDP sockets",
           "master refuses a non-listening inherited TCP socket with exit 1",
           "socket activation clears the environment after a non-listening refusal",
           "created extra listeners for the activation check",
           "installed three inherited sockets",
           "master refuses an unexpected extra inherited socket with exit 1",
           "socket activation clears the environment after an extra-socket refusal",
           "created a listener for the LISTEN_PID mismatch check",
           "installed the ignored inherited socket",
           "a LISTEN_PID mismatch ignores inherited sockets, binds --port and clears the env",
           "bind-fallback master exits on SIGTERM",
           "bind-fallback master exits 0 on SIGTERM"})
    std::printf("SKIP: %s: systemd socket activation exists only on Linux where the servers run\n", name);
#else
  // Systemd socket activation: use the passed TCP and UDP sockets instead of binding.
  ResetMaster();
  const BoundPair activated = BindLoopbackTcpUdpPair(16);
  const bool activated_ok =
      activated.tcp != kBad && activated.udp != kBad && activated.port != 0;
  const uint16_t activated_port = activated_ok ? activated.port : 0;
  Check(activated_port != 0, "bound the sockets the server will inherit");
  // Occupy another port for both protocols: a server that tries to bind it fails.
  const BoundPair occupied =
      activated_ok ? BindLoopbackTcpUdpPair(1, activated_port) : BoundPair{};
  const bool occupied_ok =
      occupied.tcp != kBad && occupied.udp != kBad && occupied.port != 0;
  const uint16_t occupied_port = occupied_ok ? occupied.port : 0;
  Check(occupied_ok && occupied_port != activated_port,
        "occupied a different port for the bind-fallback check");
  const bool pairs_ok = activated_ok && occupied_ok && occupied_port != activated_port;
  bool tcp_at_3 = false;
  bool udp_at_4 = false;
  if (pairs_ok) {
    tcp_at_3 = InstallSocketAt(3, activated.tcp);
    if (tcp_at_3) udp_at_4 = InstallSocketAt(4, activated.udp);
  }
  const bool installed = tcp_at_3 && udp_at_4;
  Check(installed, "installed inherited sockets at descriptors 3 and 4");
  const bool activation_setup_ok = pairs_ok && installed;
  if (activation_setup_ok) {
    SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
    SetEnv("LISTEN_FDS", "2");

    const fs::path data_dir2 = root / "master-activated";
    std::string occupied_text = std::to_string(occupied_port);
    std::string data_text2 = data_dir2.string();
    char* args2[] = {exe_name, port_flag, occupied_text.data(), bind_flag, bind_text.data(),
                     data_flag, data_text2.data()};
    std::atomic<int> result2{-1};
    TestLogCapture activation_log(root / "master-activated.log");
    std::thread server2([&] { result2 = larecomp_master_program_main(7, args2); });
    Reply activated_status;
    const bool activated_ready = WaitFor(result2, activated_port, "/status", &activated_status);
    Check(activated_ready && activated_status.status == 200 &&
              activated_status.body.find("\"service\":\"master\"") != std::string::npos,
          "master serves on the passed listening socket instead of binding --port");
    Check(result2.load() == -1, "master is still running while serving the inherited socket");
    if (result2.load() == -1) std::raise(SIGTERM);
    Check(WaitExit(result2), "socket-activated master exits on SIGTERM");
    StopIfStillRunning(result2);
    server2.join();
    Check(result2.load() == 0, "socket-activated master exits 0 on SIGTERM");
    const std::string activated_log_text = activation_log.Finish();
    Check(activated_log_text.find("bind: inherited") != std::string::npos,
          "socket-activated master logs that its sockets were inherited");
    Check(fs::exists(data_dir2 / "identity_master.key"),
          "socket-activated master uses --data-dir");
  }
  ClearEnv("LISTEN_PID");
  ClearEnv("LISTEN_FDS");
  if (tcp_at_3) CloseInheritedFd(3); else CloseSock(activated.tcp);
  if (udp_at_4) CloseInheritedFd(4); else CloseSock(activated.udp);
  CloseSock(occupied.tcp);
  CloseSock(occupied.udp);

  // Socket activation refuses IPv6 and extra sockets, and ignores a LISTEN_PID mismatch.
  {
    ResetMaster();
    bool ipv6_unavailable = false;
    socket_t v6 = MakeIpv6Listener(&ipv6_unavailable);
    if (v6 == kBad && ipv6_unavailable) {
      std::printf("SKIP: IPv6 loopback (::1) is unavailable; skipping the inherited IPv6 check\n");
    } else if (v6 != kBad) {
      uint16_t udp_port = 0;
      socket_t udp_for_v6 = BindLoopbackUdp(&udp_port);
      Check(udp_for_v6 != kBad, "created a UDP socket for the activation check");
      if (udp_for_v6 != kBad) {
      Check(InstallSocketAt(3, v6) && InstallSocketAt(4, udp_for_v6), "installed IPv6 and UDP fds");
      SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
      SetEnv("LISTEN_FDS", "2");
      SetEnv("LISTEN_FDNAMES", "master-tcp:master-udp");
      const fs::path bad_dir = root / "master-v6";
      std::vector<std::string> bad_args = {
          "larecomp_master_server", "--port", std::to_string(FreePortForBoth()),
          "--bind", "127.0.0.1", "--data-dir", bad_dir.string()};
      std::vector<char*> bad_argv;
      for (auto& s : bad_args) bad_argv.push_back(s.data());
      std::atomic<int> bad_result{-1};
      std::thread bad_server([&] {
        bad_result = larecomp_master_program_main(static_cast<int>(bad_argv.size()), bad_argv.data());
      });
      Check(WaitExit(bad_result, 5) && bad_result.load() == 1,
            "master refuses an inherited IPv6 socket with exit 1");
      StopIfStillRunning(bad_result);
      bad_server.join();
      Check(std::getenv("LISTEN_PID") == nullptr && std::getenv("LISTEN_FDS") == nullptr &&
                std::getenv("LISTEN_FDNAMES") == nullptr,
            "socket activation unsets LISTEN_PID, LISTEN_FDS and LISTEN_FDNAMES");
      CloseInheritedFd(3);
      CloseInheritedFd(4);
      } else {
        CloseSock(v6);
      }
    } else {
      CloseSock(v6);
      Check(false, "created an IPv6 listener for the activation check");
    }
  }
  {
    ResetMaster();
    g_stop = false;
    socket_t nonlisten = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in nl_addr{};
    nl_addr.sin_family = AF_INET;
    nl_addr.sin_addr.s_addr = htonl(0x7f000001);
    const bool nl_ok = nonlisten != kBad &&
                       bind(nonlisten, reinterpret_cast<sockaddr*>(&nl_addr), sizeof(nl_addr)) == 0;
    uint16_t udp_port = 0;
    socket_t udp_for_nl = BindLoopbackUdp(&udp_port);
    Check(nl_ok && udp_for_nl != kBad, "bound a non-listening TCP socket and a UDP socket");
    if (nl_ok && udp_for_nl != kBad) {
      Check(InstallSocketAt(3, nonlisten) && InstallSocketAt(4, udp_for_nl),
            "installed the non-listening and UDP sockets");
      SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
      SetEnv("LISTEN_FDS", "2");
      std::vector<std::string> nonlisten_args = {
          "larecomp_master_server", "--port", std::to_string(FreePortForBoth()),
          "--bind", "127.0.0.1", "--data-dir", (root / "master-nonlisten").string()};
      std::vector<char*> nonlisten_argv;
      for (auto& s : nonlisten_args) nonlisten_argv.push_back(s.data());
      std::atomic<int> nonlisten_result{-1};
      std::thread nonlisten_server([&] {
        nonlisten_result = larecomp_master_program_main(static_cast<int>(nonlisten_argv.size()),
                                                        nonlisten_argv.data());
      });
      Check(WaitExit(nonlisten_result, 5) && nonlisten_result.load() == 1,
            "master refuses a non-listening inherited TCP socket with exit 1");
      StopIfStillRunning(nonlisten_result);
      nonlisten_server.join();
      Check(std::getenv("LISTEN_PID") == nullptr && std::getenv("LISTEN_FDS") == nullptr,
            "socket activation clears the environment after a non-listening refusal");
      CloseInheritedFd(3);
      CloseInheritedFd(4);
    } else {
      CloseSock(nonlisten);
      CloseSock(udp_for_nl);
    }
  }
  {
    ResetMaster();
    uint16_t p1 = 0, p2 = 0, p3 = 0;
    socket_t s1 = MakeIpv4Listener(&p1);
    socket_t s2 = MakeIpv4Listener(&p2);
    socket_t s3 = MakeIpv4Listener(&p3);
    Check(s1 != kBad && s2 != kBad && s3 != kBad, "created extra listeners for the activation check");
    if (s1 != kBad && s2 != kBad && s3 != kBad) {
      Check(InstallSocketAt(3, s1) && InstallSocketAt(4, s2) && InstallSocketAt(5, s3),
            "installed three inherited sockets");
      SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
      SetEnv("LISTEN_FDS", "3");
      const fs::path extra_dir = root / "master-extra";
      std::vector<std::string> extra_args = {
          "larecomp_master_server", "--port", std::to_string(FreePortForBoth()),
          "--bind", "127.0.0.1", "--data-dir", extra_dir.string()};
      std::vector<char*> extra_argv;
      for (auto& s : extra_args) extra_argv.push_back(s.data());
      std::atomic<int> extra_result{-1};
      std::thread extra_server([&] {
        extra_result = larecomp_master_program_main(static_cast<int>(extra_argv.size()), extra_argv.data());
      });
      Check(WaitExit(extra_result, 5) && extra_result.load() == 1,
            "master refuses an unexpected extra inherited socket with exit 1");
      StopIfStillRunning(extra_result);
      extra_server.join();
      Check(std::getenv("LISTEN_PID") == nullptr && std::getenv("LISTEN_FDS") == nullptr,
            "socket activation clears the environment after an extra-socket refusal");
      CloseInheritedFd(3);
      CloseInheritedFd(4);
      CloseInheritedFd(5);
    } else {
      CloseSock(s1);
      CloseSock(s2);
      CloseSock(s3);
    }
  }
  {
    ResetMaster();
    uint16_t inherited_port = 0;
    socket_t inherited_listener = MakeIpv4Listener(&inherited_port);
    const uint16_t bind_port = FreePortForBoth();
    Check(inherited_listener != kBad && bind_port != 0 && inherited_port != bind_port,
          "created a listener for the LISTEN_PID mismatch check");
    if (inherited_listener != kBad && bind_port != 0) {
      Check(InstallSocketAt(3, inherited_listener), "installed the ignored inherited socket");
      SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId() + 1));
      SetEnv("LISTEN_FDS", "1");
      const fs::path bind_dir = root / "master-mismatch";
      std::vector<std::string> bind_args = {
          "larecomp_master_server", "--port", std::to_string(bind_port),
          "--bind", "127.0.0.1", "--data-dir", bind_dir.string()};
      std::vector<char*> bind_argv;
      for (auto& s : bind_args) bind_argv.push_back(s.data());
      std::atomic<int> bind_result{-1};
      std::thread bind_server([&] {
        bind_result = larecomp_master_program_main(static_cast<int>(bind_argv.size()), bind_argv.data());
      });
      Reply bind_status;
      const bool bind_ready = WaitFor(bind_result, bind_port, "/status", &bind_status);
      Check(bind_ready && bind_status.status == 200 &&
                std::getenv("LISTEN_PID") == nullptr && std::getenv("LISTEN_FDS") == nullptr,
            "a LISTEN_PID mismatch ignores inherited sockets, binds --port and clears the env");
      if (bind_result.load() == -1) std::raise(SIGTERM);
      Check(WaitExit(bind_result), "bind-fallback master exits on SIGTERM");
      StopIfStillRunning(bind_result);
      bind_server.join();
      Check(bind_result.load() == 0, "bind-fallback master exits 0 on SIGTERM");
      CloseInheritedFd(3);
    } else {
      CloseSock(inherited_listener);
    }
  }
#endif

  {
    char bad_flag[] = "--registrations-per-day";
    char bad_text[] = "text";
    char* bad_args[] = {exe_name, bad_flag, bad_text};
    Check(larecomp_master_program_main(3, bad_args) == 2,
          "a text value for a limit flag exits 2");
    char zero_flag[] = "--requests-per-ip-per-minute=0";
    char* zero_args[] = {exe_name, zero_flag};
    Check(larecomp_master_program_main(2, zero_args) == 2,
          "zero for a non-zero limit flag exits 2");
    char announce_flag[] = "--accept-announce-from";
    char bad_ip[] = "not-an-ip";
    char* ip_args[] = {exe_name, announce_flag, bad_ip};
    Check(larecomp_master_program_main(3, ip_args) == 2,
          "a bad announce allowlist address exits 2");
    char reserved_empty[] = "--reserved-names=";
    char* reserved_empty_args[] = {exe_name, reserved_empty};
    Check(larecomp_master_program_main(2, reserved_empty_args) == 2,
          "an empty --reserved-names value exits 2");
  }

  {
    // A reserved names file with a wrong line stops the start with a clear message and the line number.
    auto expect_refused = [&](const char* name, const std::string& text, const std::string& want_line,
                              const std::string& want_what, bool missing_explicit_file = false) {
      const fs::path dir = root / name;
      fs::create_directories(dir);
      if (!missing_explicit_file) {
        std::ofstream out(dir / "master_reserved_names.txt", std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
      }
      const uint16_t p = FreePortForBoth();
      std::vector<std::string> args = {"larecomp_master_server", "--port", std::to_string(p),
                                       "--bind", "127.0.0.1", "--data-dir", dir.string()};
      if (missing_explicit_file) {
        args.push_back("--reserved-names");
        args.push_back((dir / "absent.txt").string());
      }
      std::vector<char*> argv;
      for (auto& s : args) argv.push_back(s.data());
      std::atomic<int> result{-1};
      ResetMaster();
      std::string log;
      bool done = false;
      int exit_code = -1;
      {
        TestLogCapture capture(dir / "start.log");
        std::thread server([&] {
          result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data());
        });
        done = WaitExit(result, 5);
        if (!done) {
          std::raise(SIGTERM);
          WaitExit(result, 5);
        }
        server.join();
        exit_code = result.load();
        log = capture.Finish();
      }
      Check(done && exit_code == 1, std::string(name) + ": refused at start with exit 1");
      if (missing_explicit_file) {
        Check(log.find("reserved names:") != std::string::npos && log.find("cannot read") != std::string::npos &&
                  log.find("absent.txt") != std::string::npos,
              std::string(name) + ": an explicit file that is missing is named in the message");
      } else {
        Check(log.find("reserved names:") != std::string::npos &&
                  log.find("master_reserved_names.txt") != std::string::npos &&
                  log.find(want_line) != std::string::npos && log.find(want_what) != std::string::npos,
              std::string(name) + ": wrong line refused with its line number and reason");
      }
    };
    expect_refused("reserved-bad-fingerprint", "# header\nGoodName\nBadName\t12345\n", "line 3",
                   "invalid key fingerprint");
    expect_refused("reserved-duplicate", "Quartz\nqu4rtz\n", "line 2", "duplicate reserved name");
    expect_refused("reserved-bad-name", "ThisNameIsWayTooLong\n", "line 1", "invalid name");
    expect_refused("reserved-missing-fingerprint", "GoodName\nBadName\t\n", "line 2",
                   "missing fingerprint");
    expect_refused("reserved-missing-file", "", "", "", true);
  }

  {
    // The reserved names file is read at start, again after a restart, and an old game client
    // reads the answer to a reserved claim as the familiar "taken".
    const fs::path dir = root / "master-reserved-names";
    fs::create_directories(dir);
    uint8_t seed_o[32] = {21}, seed_l[32] = {22}, seed_x[32] = {23};
    const id::KeyPair reserved_other = id::KeyPairFromSeed(seed_o);
    const id::KeyPair reserved_listed = id::KeyPairFromSeed(seed_l);
    const id::KeyPair reserved_owner = id::KeyPairFromSeed(seed_x);
    const fs::path list = dir / "master_reserved_names.txt";
    auto write_list = [&](const std::string& text) {
      std::ofstream out(list, std::ios::binary | std::ios::trunc);
      out.write(text.data(), static_cast<std::streamsize>(text.size()));
    };
    write_list("# reserved names\nQuartz\nMascot\t" + id::Fingerprint(reserved_listed.pub) + "\n");
    Check(id::kTicketVersion == 1 && std::string(id::kMasterPath) == "/identity/v1",
          "old clients' answer: the identity protocol version and path are unchanged");
    uint16_t first_port = FreePortForBoth();
    Check(first_port != 0, "found a loopback port for the reserved names check");
    if (first_port != 0) {
      std::vector<std::string> args = {"larecomp_master_server", "--port", std::to_string(first_port),
                                       "--bind", "127.0.0.1", "--data-dir", dir.string()};
      std::vector<char*> argv;
      for (auto& s : args) argv.push_back(s.data());
      std::atomic<int> result{-1};
      ResetMaster();
      std::thread server([&] {
        result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data());
      });
      Reply status;
      Check(WaitFor(result, first_port, "/status", &status) && status.status == 200,
            "master with a reserved names file starts");
      const Reply quartz = HttpCall(first_port, "POST", id::kMasterPath, ClaimRequest(reserved_other, "Quartz"));
      Check(quartz.status == 200 && quartz.body.find("status=taken\n") == 0 &&
                quartz.body.find("owner_nick=") != std::string::npos &&
                quartz.body.find("status=reserved") == std::string::npos,
            "an old client gets the known taken answer for a reserved name with no key");
      const Reply look_alike = HttpCall(first_port, "POST", id::kMasterPath, ClaimRequest(reserved_owner, "qu4rtz"));
      Check(look_alike.status == 200 && look_alike.body.find("status=taken\n") == 0,
            "the reserved names file comparison covers NormalizeNick look-alikes");
      const Reply wrong_key = HttpCall(first_port, "POST", id::kMasterPath, ClaimRequest(reserved_other, "Mascot"));
      Check(wrong_key.status == 200 && wrong_key.body.find("status=taken\n") == 0,
            "a key not listed gets the known taken answer for a reserved name with a key");
      const Reply listed = HttpCall(first_port, "POST", id::kMasterPath, ClaimRequest(reserved_listed, "Mascot"));
      std::map<std::string, std::string> listed_fields;
      id::ParseFields(listed.body, listed_fields);
      id::Ticket ticket{};
      const Reply pub_reply = HttpCall(first_port, "GET", id::kMasterKeyPath);
      std::string pub_hex = pub_reply.body;
      while (!pub_hex.empty() && (pub_hex.back() == '\n' || pub_hex.back() == '\r')) pub_hex.pop_back();
      uint8_t master_pub[32] = {};
      const bool ticket_ok =
          listed_fields.count("ticket") &&
          id::FromHex(listed_fields["ticket"], reinterpret_cast<uint8_t*>(&ticket), sizeof(ticket)) &&
          ticket.body.version == id::kTicketVersion && id::TicketNick(ticket) == "Mascot" &&
          std::memcmp(ticket.body.pubkey, reserved_listed.pub, 32) == 0 &&
          id::FromHex(pub_hex, master_pub, 32) && id::CheckTicket(master_pub, ticket, id::NowUnix());
      Check(listed.status == 200 && listed.body.find("status=ok\n") == 0 && ticket_ok,
            "the listed key gets an ok answer and a valid version 1 ticket from the old clients' endpoint");
      if (result.load() == -1) std::raise(SIGTERM);
      Check(WaitExit(result), "master with reserved names exits on SIGTERM");
      server.join();
      Check(result.load() == 0, "master with reserved names exits 0 on SIGTERM");
    }

    // Edit the list and restart: the new list is read again, and the holder of a reserved name is logged at start.
    write_list("Mascot\t" + id::Fingerprint(reserved_listed.pub) + "\nReplacement\t" +
               id::Fingerprint(reserved_owner.pub) + "\n");
    uint16_t second_port = FreePortForBoth();
    Check(second_port != 0, "found a loopback port for the restart check");
    if (second_port != 0) {
      std::vector<std::string> args = {"larecomp_master_server", "--port", std::to_string(second_port),
                                       "--bind", "127.0.0.1", "--data-dir", dir.string()};
      std::vector<char*> argv;
      for (auto& s : args) argv.push_back(s.data());
      std::atomic<int> result{-1};
      ResetMaster();
      std::string log;
      {
        TestLogCapture capture(dir / "restart.log");
        std::thread server([&] {
          result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data());
        });
        Reply status;
        Check(WaitFor(result, second_port, "/status", &status) && status.status == 200,
              "master restarts with the changed reserved names file");
        const Reply old_name = HttpCall(second_port, "POST", id::kMasterPath, ClaimRequest(reserved_other, "Quartz"));
        Check(old_name.status == 200 && old_name.body.find("status=ok\n") == 0,
              "after a restart a name taken out of the reserved file can be claimed");
        const Reply replacement_wrong =
            HttpCall(second_port, "POST", id::kMasterPath, ClaimRequest(reserved_other, "Replacement"));
        Check(replacement_wrong.status == 200 && replacement_wrong.body.find("status=taken\n") == 0,
              "after a restart a name added to the reserved file is refused to other keys");
        const Reply replacement_ok =
            HttpCall(second_port, "POST", id::kMasterPath, ClaimRequest(reserved_owner, "Replacement"));
        Check(replacement_ok.status == 200 && replacement_ok.body.find("status=ok\n") == 0,
              "after a restart the listed key of the new reserved name may claim it");
        const Reply kept = HttpCall(second_port, "POST", id::kMasterPath, ClaimRequest(reserved_listed, "Mascot"));
        Check(kept.status == 200 && kept.body.find("status=ok\n") == 0,
              "the holder of a reserved name whose key is listed keeps it after a restart");
        if (result.load() == -1) std::raise(SIGTERM);
        Check(WaitExit(result), "restarted master with reserved names exits on SIGTERM");
        server.join();
        log = capture.Finish();
        Check(result.load() == 0, "restarted master with reserved names exits 0 on SIGTERM");
      }
      Check(log.find("reserved names: 2 in ") != std::string::npos,
            "the start log counts the reserved names file that was read");
      Check(log.find("reserved name \"Mascot\" is kept by its current holder") != std::string::npos,
            "the start log says the holder of a reserved name keeps it");
    }
  }

  {
    // --reserved-names reads a list from the given file instead of the data directory's default.
    const fs::path dir = root / "master-reserved-option";
    fs::create_directories(dir);
    uint8_t seed_a[32] = {31}, seed_b[32] = {32};
    const id::KeyPair listed = id::KeyPairFromSeed(seed_a);
    const id::KeyPair other = id::KeyPairFromSeed(seed_b);
    const fs::path list = root / "custom-reserved-names.txt";
    {
      std::ofstream out(list, std::ios::binary | std::ios::trunc);
      out << "Pilot\t" << id::Fingerprint(listed.pub) << "\n";
    }
    const uint16_t p = FreePortForBoth();
    Check(p != 0, "found a loopback port for the reserved names option check");
    if (p != 0) {
      std::vector<std::string> args = {"larecomp_master_server", "--port", std::to_string(p),
                                       "--bind", "127.0.0.1", "--data-dir", dir.string(),
                                       "--reserved-names", list.string()};
      std::vector<char*> argv;
      for (auto& s : args) argv.push_back(s.data());
      std::atomic<int> result{-1};
      ResetMaster();
      std::thread server([&] {
        result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data());
      });
      Reply status;
      Check(WaitFor(result, p, "/status", &status) && status.status == 200,
            "master starts with a --reserved-names file outside the data directory");
      const Reply wrong = HttpCall(p, "POST", id::kMasterPath, ClaimRequest(other, "Pilot"));
      Check(wrong.status == 200 && wrong.body.find("status=taken\n") == 0,
            "the list given with --reserved-names is enforced");
      const Reply right = HttpCall(p, "POST", id::kMasterPath, ClaimRequest(listed, "Pilot"));
      Check(right.status == 200 && right.body.find("status=ok\n") == 0,
            "the listed key claims a name from the --reserved-names file");
      if (result.load() == -1) std::raise(SIGTERM);
      Check(WaitExit(result), "master with a --reserved-names file exits on SIGTERM");
      server.join();
      Check(result.load() == 0, "master with a --reserved-names file exits 0 on SIGTERM");
    }
  }

  fake_one.reset();  // Windows does not delete an open database
  fs::remove_all(root);
  state->finished = true;
  std::printf("master server: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}

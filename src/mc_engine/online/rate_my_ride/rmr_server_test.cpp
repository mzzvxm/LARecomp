// Host test of the Rate My Ride server's contract: --data-dir, version,
// loopback /status, SIGTERM save and exit, and systemd socket activation.
// No game, no SDK and no real server: all sockets are on loopback.
//
//   cmake --build <build dir> --target larecomp_rmr_server_test
//   <build dir>/larecomp_rmr_server_test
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
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#define main larecomp_rmr_program_main
#include "rmr_server_main.cpp"
#undef main

#include "../server_status.h"
#include "../server_version.h"
#include "../test_log_capture.h"
#include "../test_host_env.h"
#include "../sqlite_store.h"

#ifndef LARECOMP_TEST_SERVER_VERSION
#error "server host tests need the expected version define from the build"
#endif

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

#if defined(_WIN32)
using sock_t = SOCKET;
constexpr sock_t kBad = INVALID_SOCKET;
#else
using sock_t = int;
constexpr sock_t kBad = -1;
#endif

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

void CloseSock(sock_t s) {
  if (s == kBad) return;
#if defined(_WIN32)
  closesocket(s);
#else
  close(s);
#endif
}

bool SendAll(sock_t s, const std::string& data) {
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

std::string ReadTcp(sock_t s, int seconds) {
  std::string raw;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (raw.find("\r\n\r\n") == std::string::npos) {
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
    char buf[1024];
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    raw.append(buf, static_cast<size_t>(n));
  }
  return raw;
}

bool HasReadableData(sock_t s, int milliseconds) {
  if (s == kBad) return false;
  fd_set rd;
  FD_ZERO(&rd);
  FD_SET(s, &rd);
  timeval tv{0, milliseconds * 1000};
  if (select(static_cast<int>(s) + 1, &rd, nullptr, nullptr, &tv) <= 0) return false;
  char byte = 0;
  return recv(s, &byte, 1, MSG_PEEK) > 0;
}

bool ReadableWithin(sock_t s, int milliseconds) {
  if (s == kBad) return false;
  fd_set rd;
  FD_ZERO(&rd);
  FD_SET(s, &rd);
  timeval tv{0, milliseconds * 1000};
  return select(static_cast<int>(s) + 1, &rd, nullptr, nullptr, &tv) > 0;
}

std::string ReadPaced(sock_t s, int chunk, int pause_ms, int seconds) {
  const size_t rate = static_cast<size_t>((std::max)(chunk, 1)) * 1000 /
                      static_cast<size_t>((std::max)(pause_ms, 1));
  std::string raw;
  const auto start = std::chrono::steady_clock::now();
  const auto deadline = start + std::chrono::seconds(seconds);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto due = start + std::chrono::microseconds(
                                 static_cast<unsigned long long>(raw.size()) * 1000000ull / rate);
    const auto now = std::chrono::steady_clock::now();
    if (now < due) {
      const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(due - now);
      if (wait.count() > 0) std::this_thread::sleep_for(wait);
      continue;
    }
    if (!ReadableWithin(s, 50)) continue;
    char buf[4096];
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    raw.append(buf, static_cast<size_t>(n));
  }
  return raw;
}

bool CompletePhoto(const std::string& raw, size_t bytes) {
  if (raw.find(" 200 ") == std::string::npos) return false;
  const size_t head_end = raw.find("\r\n\r\n");
  return head_end != std::string::npos && raw.size() - (head_end + 4) >= bytes;
}

sock_t OpenTcp(uint16_t port, uint32_t source = 0, int receive_buffer = 0) {
  sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kBad) return kBad;
  if (receive_buffer > 0) {
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&receive_buffer),
               sizeof(receive_buffer));
  }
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
               const std::vector<uint8_t>& body = {}, uint32_t source_ipv4 = 0) {
  Reply reply;
  sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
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
  if (!body.empty()) request.append(reinterpret_cast<const char*>(body.data()), body.size());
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
  const size_t ct = head.find("Content-Type: ");
  if (ct != std::string::npos) {
    const size_t end = head.find("\r\n", ct);
    reply.content_type = head.substr(ct + 14, end == std::string::npos ? end : end - ct - 14);
  }
  return reply;
}

int HeaderOnlyStatus(uint16_t port, const std::string& method, const std::string& path,
                     size_t content_length) {
  sock_t s = OpenTcp(port);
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

uint16_t FreePort() {
  sock_t probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (probe == kBad) return 0;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(0x7f000001);
  socklen_t len = sizeof(addr);
  const bool ok = bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                  getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) == 0;
  CloseSock(probe);
  return ok ? ntohs(addr.sin_port) : 0;
}

struct BoundListener {
  sock_t s = kBad;
  uint16_t port = 0;
};

BoundListener BindLoopbackTcpListener(int backlog, uint16_t avoid = 0) {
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
    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBad) {
      note_error();
      continue;
    }
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(s, backlog) != 0) {
      note_error();
      CloseSock(s);
      continue;
    }
    socklen_t len = sizeof(addr);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
      const uint16_t port = ntohs(addr.sin_port);
      if (port != 0 && port != avoid) return BoundListener{s, port};
    }
    note_error();
    CloseSock(s);
  }
  std::fprintf(stderr, "BindLoopbackTcpListener failed after 50 attempts (last WSA error %d, errno %d)\n",
               last_wsa, last_errno);
  return {};
}

bool InstallSocketAt(int fd_number, sock_t s) {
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

sock_t MakeIpv6Listener(bool* unavailable = nullptr) {
  sock_t s = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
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
  a6.sin6_addr.s6_addr[15] = 1;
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

sock_t MakeIpv4Listener(uint16_t* port_out) {
  sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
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
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (!state->finished.load() && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!state->finished.load()) {
      std::fprintf(stderr, "FAIL: Rate My Ride server test timed out\n");
      std::fflush(stderr);
      std::_Exit(1);
    }
  });
  watchdog.detach();

  const fs::path root = fs::temp_directory_path() /
      ("larecomp_rmr_server_test_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);

  // --data-dir, version, /status, storage and SIGTERM.
  const uint16_t port = FreePort();
  Check(port != 0, "found a loopback port");
  if (port == 0) return 1;
  const fs::path data_dir = root / "rmr-data";
  std::string port_text = std::to_string(port);
  std::string bind_text = "127.0.0.1";
  std::string data_text = data_dir.string();
  char exe_name[] = "larecomp_rmr_server";
  char port_flag[] = "--port", bind_flag[] = "--bind", data_flag[] = "--data-dir";
  char short_data_flag[] = "-d";
  char* args[] = {exe_name, port_flag, port_text.data(), bind_flag, bind_text.data(),
                  data_flag, data_text.data()};
  std::atomic<int> result{-1};
  g_stop = false;
  std::thread server([&] { result = larecomp_rmr_program_main(7, args); });

  Reply status;
  const bool ready = WaitFor(result, port, "/status", &status);
  Check(ready && status.status == 200, "Rate My Ride answers GET /status on loopback");
  Check(status.content_type.find("application/json") != std::string::npos,
        "Rate My Ride /status is JSON");
  Check(status.body.find("\"service\":\"rmr\"") != std::string::npos,
        "Rate My Ride /status names its service");
  Check(std::string(LARECOMP_TEST_SERVER_VERSION).size() > 0 &&
            status.body.find("\"version\":\"" +
                             std::string(LARECOMP_TEST_SERVER_VERSION) + "\"") != std::string::npos,
        "Rate My Ride /status reports the compiled-in version");
  Check(status.body.find("\"started\":") != std::string::npos &&
            status.body.find("\"pid\":" +
                             std::to_string(larecomp::online::CurrentProcessId())) != std::string::npos,
        "Rate My Ride /status reports started and pid");
  Check(status.body.find("\"rides\":0") != std::string::npos &&
            status.body.find("\"leaderboards\":") != std::string::npos,
        "Rate My Ride /status reports its service fields");
  Check(fs::exists(data_dir / "files") && fs::exists(data_dir / "leaderboards"),
        "Rate My Ride keeps its data under --data-dir");

  rmr::Request upload;
  upload.op = rmr::Op::kUpload;
  upload.gamertag = "Driver";
  std::vector<uint8_t> photo(rmr::kMaxPhotoBytes, 0);
  photo[0] = 0xFF;
  photo[1] = 0xD8;
  upload.files = {{1, 2, 3}, photo};
  upload.userdata = {1};
  const Reply uploaded = HttpCall(port, "POST", rmr::kHttpPath, rmr::EncodeRequest(upload));
  rmr::Response ride;
  Check(uploaded.status == 200 &&
            rmr::DecodeResponse(std::vector<uint8_t>(uploaded.body.begin(), uploaded.body.end()),
                                ride) &&
            ride.err == rmr::kOk && ride.records.size() == 1,
        "Rate My Ride stores a ride under --data-dir");
  Check(fs::exists(data_dir / "rmr.sqlite3") && !fs::is_empty(data_dir / "files"),
        "ride SQLite database and file are written under --data-dir");
  const Reply status_after_upload = HttpCall(port, "GET", "/status");
  Check(status_after_upload.body.find("\"rides\":1") != std::string::npos,
        "Rate My Ride /status reports the ride count");
  const bool loopback2 = SecondLoopbackAvailable();
  if (loopback2) {
    const Reply status_second_loopback = HttpCall(port, "GET", "/status", {}, 0x7f000002);
    Check(status_second_loopback.status == 200 &&
              status_second_loopback.body.find("\"service\":\"rmr\"") != std::string::npos,
          "Rate My Ride /status answers a real second loopback address");
  } else {
    SkipSecondLoopback("Rate My Ride /status answers a real second loopback address");
  }
  {
    sock_t oversize = OpenTcp(port);
    const std::string head = "POST " + std::string(rmr::kHttpPath) +
                             " HTTP/1.1\r\nHost: localhost\r\nContent-Length: 500000\r\n\r\n";
    const bool sent = oversize != kBad && SendAll(oversize, head);
    const std::string reply = sent ? ReadTcp(oversize, 3) : std::string();
    Check(sent && reply.find(" 413 ") != std::string::npos,
          "Rate My Ride rejects a body above its upload request cap");
    if (oversize != kBad) CloseSock(oversize);
  }
  Check(HeaderOnlyStatus(port, "POST", rmr::kHttpPath, rmr::kMaxServerRequestBytes + 1) == 413 &&
            HeaderOnlyStatus(port, "POST", lb::kHttpPath, rmr::net::kLeaderboardBodyBytes + 1) == 413,
        "Rate My Ride rejects bodies above the upload and leaderboard route caps before reading them");
  {
    rmr::Request full;
    full.op = rmr::Op::kUpload;
    full.token.fill(0x5A);
    full.gamertag = "FullSizeDriver1";
    std::vector<uint8_t> car(rmr::kMaxCarBytes, 0x42);
    std::vector<uint8_t> photo1(rmr::kMaxPhotoBytes, 0);
    std::vector<uint8_t> photo2(rmr::kMaxPhotoBytes, 0);
    photo1[0] = 0xFF;
    photo1[1] = 0xD8;
    photo2[0] = 0xFF;
    photo2[1] = 0xD8;
    full.files = {car, photo1, photo2};
    full.userdata.assign(rmr::kUserDataMax, 1);
    const std::vector<uint8_t> encoded = rmr::EncodeRequest(full);
    const Reply full_reply = HttpCall(port, "POST", rmr::kHttpPath, encoded);
    rmr::Response full_ride;
    Check(encoded.size() <= rmr::kMaxServerRequestBytes && full_reply.status == 200 &&
              rmr::DecodeResponse(std::vector<uint8_t>(full_reply.body.begin(),
                                                       full_reply.body.end()),
                                  full_ride) &&
              full_ride.err == rmr::kOk && full_ride.records.size() == 1 &&
              full_ride.records[0].file_count == 3 &&
              full_ride.records[0].file_sizes[0] == rmr::kMaxCarBytes &&
              full_ride.records[0].file_sizes[1] == rmr::kMaxPhotoBytes &&
              full_ride.records[0].file_sizes[2] == rmr::kMaxPhotoBytes,
          "Rate My Ride accepts a full upload of the largest car and two largest photos");
  }

  // /status refuses a non-loopback peer.
  std::string error;
  {
    const fs::path fake_data = root / "fake-rmr";
    const fs::path fake_boards_dir = root / "fake-lb";
    rmr::Store fake_store(fake_data);
    lb::Store fake_boards(fake_boards_dir);
    Check(fake_store.Open(&error) && fake_boards.Open(&error),
          "open separate stores for handler checks");
    fake_store.AttachBoards(&fake_boards);
    rmr::net::HttpRequest fake_req;
    fake_req.method = "GET";
    fake_req.path = "/status";
    fake_req.peer = "203.0.113.5:5555";
    rmr::net::HttpResponse fake_res;
    HandleRmrHttp(fake_req, fake_res, fake_store, fake_boards, false, 4321);
    Check(fake_res.status == 404, "/status refuses a non-loopback peer with 404");
    fake_req.peer = "127.0.0.1:5555";
    fake_res = rmr::net::HttpResponse{};
    HandleRmrHttp(fake_req, fake_res, fake_store, fake_boards, false, 4321);
    const std::string fake_body(fake_res.body.begin(), fake_res.body.end());
    Check(fake_res.status == 200 && fake_body.find("\"started\":4321") != std::string::npos &&
              fake_body.find("\"rides\":0") != std::string::npos,
          "/status answers a loopback peer from the handler");
  }
  {
    lb::Request lb_write;
    lb_write.op = lb::Op::kWrite;
    lb_write.gamertag = "Driver";
    lb_write.view = 5;
    lb_write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 77}};
    const Reply lb_reply =
        HttpCall(port, "POST", lb::kHttpPath, lb::EncodeRequest(lb_write));
    lb::Response lb_response;
    Check(lb_reply.status == 200 &&
              lb::DecodeResponse(std::vector<uint8_t>(lb_reply.body.begin(), lb_reply.body.end()),
                                 lb_response) &&
              lb_response.err == lb::kOk,
          "leaderboard write through the server succeeds before SIGTERM");
  }
  sock_t trickle = OpenTcp(port);
  Check(trickle != kBad && SendAll(trickle, "POST / HTTP/1.1\r\nHost: localhost\r\n"
                                            "Content-Length: 400000\r\n\r\nx"),
        "opened a trickling upload before SIGTERM");
  sock_t slow_reader = kBad;
  if (ride.records.size() == 1 && ride.records[0].file_count >= 2) {
    rmr::Request download;
    download.op = rmr::Op::kDownload;
    download.token = upload.token;
    download.record_id = ride.records[0].id;
    download.file_id = ride.records[0].file_ids[1];
    download.max_bytes = rmr::kMaxPhotoBytes;
    const std::vector<uint8_t> body = rmr::EncodeRequest(download);
    std::string request = "POST " + std::string(rmr::kHttpPath) +
                          " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/octet-stream"
                          "\r\nContent-Length: " + std::to_string(body.size()) +
                          "\r\nConnection: close\r\n\r\n";
    request.append(reinterpret_cast<const char*>(body.data()), body.size());
    slow_reader = OpenTcp(port, 0, 4096);
    Check(slow_reader != kBad && SendAll(slow_reader, request),
          "opened a slow reader for the large ride photo before SIGTERM");
  } else {
    Check(false, "upload stored a ride with a photo for the slow-reader check");
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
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

  // SIGTERM stops the server, keeps the saved ride and exits 0.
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
        trickle_closed = true;
        break;
      }
    }
  }
  if (trickle != kBad) CloseSock(trickle);
  if (slow_reader != kBad) CloseSock(slow_reader);
  server.join();
  Check(stopped, "Rate My Ride exits on SIGTERM");
  Check(result.load() == 0, "Rate My Ride exits 0 on SIGTERM");
  Check(stopped && stop_elapsed < std::chrono::seconds(5),
        "Rate My Ride stops and saves within 5 s while an upload trickles");
  Check(trickle_closed, "the stop closes the partial upload socket");
  Check(stopped && stop_elapsed < std::chrono::seconds(5),
        "Rate My Ride stops and saves within 5 s while a large response is unread");
  Check(!HttpCall(port, "GET", "/status").ok, "Rate My Ride stops listening after SIGTERM");
  Check(fs::exists(data_dir / "rmr.sqlite3"), "SIGTERM keeps the SQLite ride database on disk");
  Check(fs::exists(data_dir / "leaderboards" / "leaderboards.sqlite3"),
        "SIGTERM writes the leaderboards database back to disk");
  {
    larecomp::online::SqliteDb boards_fresh;
    Check(boards_fresh.Open(data_dir / "leaderboards" / "leaderboards.sqlite3", true, &error),
          "a fresh connection opens the leaderboards SQLite database after SIGTERM");
    larecomp::online::SqliteStatement count;
    larecomp::online::SqliteStatement rating;
    bool row = false;
    Check(boards_fresh.Prepare(count, "SELECT COUNT(*) FROM view_rows WHERE view_id = 5;",
                               &error) &&
              count.Step(&row, &error) && row && count.ColumnInt(0) == 1,
          "a fresh connection reads the leaderboard row written before SIGTERM");
    row = false;
    Check(boards_fresh.Prepare(rating,
                               "SELECT bits FROM view_cells WHERE view_id = 5 AND attr = 0xFFFE;",
                               &error) &&
              rating.Step(&row, &error) && row && rating.ColumnInt(0) == 77,
          "the leaderboard row written before SIGTERM keeps its value after exit");
  }
  {
    larecomp::online::SqliteDb fresh;
    bool rows = false;
    larecomp::online::SqliteStatement count;
    const bool opened = fresh.Open(data_dir / "rmr.sqlite3", true, &error);
    const bool counted = fresh.Prepare(count, "SELECT COUNT(*) FROM records;", &error) &&
                         count.Step(&rows, &error) && rows;
    Check(opened && counted && count.ColumnInt(0) == 2,
          "a fresh connection reads the rides back after the SIGTERM shutdown flush");
    larecomp::online::SqliteStatement tag;
    bool tag_row = false;
    Check(fresh.Prepare(tag, "SELECT gamertag FROM records ORDER BY id LIMIT 1;", &error) &&
              tag.Step(&tag_row, &error) && tag_row && tag.ColumnText(0) == "Driver",
          "the shutdown-flushed record keeps its fields");
  }
  {
    rmr::Store reopened(data_dir);
    Check(reopened.Open(&error) && reopened.record_count() == 2,
          "ride survives a Rate My Ride restart after SIGTERM");
  }

  // The global body budget refuses a request before reading its body and frees when a request finishes.
  {
    const uint16_t budget_port = FreePort();
    const fs::path budget_dir = root / "rmr-budget";
    Check(budget_port != 0, "found a loopback port for the body budget check");
    if (budget_port != 0) {
      g_stop = false;
      rmr::Request table;
      table.op = rmr::Op::kTableSize;
      const std::vector<uint8_t> body = rmr::EncodeRequest(table);
      const std::string budget_text = std::to_string(body.size() + 5);
      std::string budget_port_text = std::to_string(budget_port);
      std::string budget_dir_text = budget_dir.string();
      std::vector<std::string> budget_args = {
          exe_name, "--port", budget_port_text, "--bind", "127.0.0.1",
          "--data-dir", budget_dir_text, "--http-body-budget", budget_text};
      std::vector<char*> budget_argv;
      for (auto& s : budget_args) budget_argv.push_back(s.data());
      std::atomic<int> budget_result{-1};
      std::thread budget_server([&] {
        budget_result = larecomp_rmr_program_main(static_cast<int>(budget_argv.size()), budget_argv.data());
      });
      Reply budget_status;
      const bool budget_ready =
          WaitFor(budget_result, budget_port, "/status", &budget_status) && budget_status.status == 200;
      Check(budget_ready, "Rate My Ride starts with a custom body budget");
      sock_t held = kBad, rejected = kBad;
      bool held_body_sent = false, rejected_sent = false, first_done = false, later_ok = false;
      if (budget_ready) {
        const std::string head = "POST " + std::string(rmr::kHttpPath) +
                                 " HTTP/1.1\r\nHost: localhost\r\nContent-Length: " +
                                 std::to_string(body.size()) + "\r\n\r\n";
        held = OpenTcp(budget_port);
        held_body_sent = held != kBad && SendAll(held, head + std::string(1, static_cast<char>(body[0])));
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        rejected = OpenTcp(budget_port);
        rejected_sent = rejected != kBad && SendAll(rejected, head);
        const std::string refused = rejected_sent ? ReadTcp(rejected, 2) : std::string();
        Check(rejected_sent && refused.find(" 503 ") != std::string::npos,
              "the body budget refuses a request past its limit with 503 before its body");
        if (held_body_sent) {
          held_body_sent = SendAll(held, std::string(reinterpret_cast<const char*>(body.data() + 1),
                                                     body.size() - 1));
          const std::string first_reply = held_body_sent ? ReadTcp(held, 3) : std::string();
          first_done = first_reply.find(" 200 ") != std::string::npos;
        }
        Check(first_done, "a body that fits the budget completes normally");
        const auto retry_end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!later_ok && std::chrono::steady_clock::now() < retry_end) {
          sock_t later = OpenTcp(budget_port);
          if (later == kBad) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
          }
          std::string request = head;
          request.append(reinterpret_cast<const char*>(body.data()), body.size());
          if (SendAll(later, request)) {
            const std::string reply = ReadTcp(later, 2);
            later_ok = reply.find(" 200 ") != std::string::npos;
          }
          CloseSock(later);
          if (!later_ok) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        Check(later_ok, "the body budget is freed when a request finishes");
      }
      if (held != kBad) CloseSock(held);
      if (rejected != kBad) CloseSock(rejected);
      if (budget_result.load() == -1) std::raise(SIGTERM);
      const bool budget_exited = WaitExit(budget_result, 5);
      StopIfStillRunning(budget_result);
      budget_server.join();
      Check(budget_exited && budget_result.load() == 0,
            "the body-budget server exits 0 on SIGTERM");
    }
  }

  // Response sends have a rate floor and run on at most two large-send workers;
  // request workers stay free for small requests.
  {
    const uint16_t response_port = FreePort();
    Check(response_port != 0, "found a loopback port for the response checks");
    if (response_port != 0 && ride.records.size() == 1 && ride.records[0].file_count >= 2) {
      std::string response_port_text = std::to_string(response_port);
      std::string response_dir_text = data_dir.string();
      char* response_args[] = {exe_name, port_flag, response_port_text.data(), bind_flag,
                               bind_text.data(), data_flag, response_dir_text.data()};
      g_stop = false;
      std::atomic<int> response_result{-1};
      std::thread response_server([&] {
        response_result = larecomp_rmr_program_main(7, response_args);
      });
      Reply response_status;
      const bool response_ready =
          WaitFor(response_result, response_port, "/status", &response_status) &&
          response_status.status == 200;
      Check(response_ready, "Rate My Ride starts for the response checks");
      auto download_body = [&] {
        rmr::Request download;
        download.op = rmr::Op::kDownload;
        download.token = upload.token;
        download.record_id = ride.records[0].id;
        download.file_id = ride.records[0].file_ids[1];
        download.max_bytes = rmr::kMaxPhotoBytes;
        return rmr::EncodeRequest(download);
      };
      auto download_request = [&] {
        const std::vector<uint8_t> body = download_body();
        std::string request = "POST " + std::string(rmr::kHttpPath) +
                              " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/octet-stream"
                              "\r\nContent-Length: " + std::to_string(body.size()) +
                              "\r\nConnection: close\r\n\r\n";
        request.append(reinterpret_cast<const char*>(body.data()), body.size());
        return request;
      };
      if (response_ready) {
        if (loopback2) {
        {
          sock_t slow = OpenTcp(response_port, 0x7f000008, 4096);
          const bool sent = slow != kBad && SendAll(slow, download_request());
          const auto started = std::chrono::steady_clock::now();
          bool closed = false;
          size_t received = 0;
          if (sent) {
            const auto slow_until = started + std::chrono::milliseconds(7000);
            while (std::chrono::steady_clock::now() < slow_until) {
              if (!ReadableWithin(slow, 60)) continue;
              char chunk[512];
              const int n = recv(slow, chunk, sizeof(chunk), 0);
              if (n <= 0) {
                closed = true;
                break;
              }
              received += static_cast<size_t>(n);
              std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
            const auto deadline = started + std::chrono::seconds(10);
            while (!closed && std::chrono::steady_clock::now() < deadline) {
              if (!ReadableWithin(slow, 100)) continue;
              char chunk[4096];
              const int n = recv(slow, chunk, sizeof(chunk), 0);
              if (n <= 0) {
                closed = true;
                break;
              }
              received += static_cast<size_t>(n);
            }
          }
          const auto elapsed = std::chrono::steady_clock::now() - started;
          Check(sent && closed && received < photo.size() && elapsed < std::chrono::seconds(10),
                "a slow-reading photo response is cut short by the send rate floor");
          if (slow != kBad) CloseSock(slow);
        }
        {
          sock_t stalled = OpenTcp(response_port, 0x7f000009, 4096);
          const bool sent = stalled != kBad && SendAll(stalled, download_request());
          if (sent) std::this_thread::sleep_for(std::chrono::milliseconds(2950));
          const std::string raw = sent ? ReadPaced(stalled, 1024, 16, 8) : std::string();
          Check(sent && CompletePhoto(raw, photo.size()),
                "a stalled reader finishes a full photo after the rate grace");
          if (stalled != kBad) CloseSock(stalled);
        }
        {
          sock_t patient = OpenTcp(response_port, 0x7f00000a, 4096);
          const bool sent = patient != kBad && SendAll(patient, download_request());
          if (sent) std::this_thread::sleep_for(std::chrono::milliseconds(2900));
          // 512 bytes per 20 ms is 25 KiB/s. At 25 ms the reader only manages
          // 20 KiB/s, one 16 KiB send buffer above the floor in four seconds.
          const std::string raw = sent ? ReadPaced(patient, 512, 20, 15) : std::string();
          Check(sent && CompletePhoto(raw, photo.size()),
                "a reader at about 25 KB/s receives a full photo");
          if (patient != kBad) CloseSock(patient);
        }
        {
          std::vector<sock_t> hold;
          for (uint32_t i = 0; i < 2; ++i) {
            sock_t s = OpenTcp(response_port, 0x7f000040, 4096);
            if (s != kBad && SendAll(s, download_request())) hold.push_back(s);
            else if (s != kBad) CloseSock(s);
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(300));
          const auto start = std::chrono::steady_clock::now();
          const Reply other = HttpCall(response_port, "POST", rmr::kHttpPath, download_body(),
                                       0x7f000041);
          const auto elapsed = std::chrono::steady_clock::now() - start;
          rmr::Response fetched;
          const bool decoded = other.status == 200 &&
              rmr::DecodeResponse(std::vector<uint8_t>(other.body.begin(), other.body.end()), fetched) &&
              fetched.err == rmr::kOk && fetched.data.size() == photo.size();
          Check(hold.size() == 2 && decoded &&
                    elapsed < std::chrono::seconds(2),
                "one address cannot hold both large sends");
          for (sock_t s : hold) CloseSock(s);
          std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        {
          std::vector<sock_t> hold;
          for (uint32_t i = 0; i < 2; ++i) {
            sock_t s = OpenTcp(response_port, 0x7f000050 + i, 4096);
            if (s != kBad && SendAll(s, download_request())) hold.push_back(s);
            else if (s != kBad) CloseSock(s);
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(300));
          sock_t queued = OpenTcp(response_port, 0x7f000052, 4096);
          const bool sent = queued != kBad && SendAll(queued, download_request());
          const std::string raw = sent ? ReadTcp(queued, 4) : std::string();
          Check(hold.size() == 2 && sent && raw.find(" 503 ") != std::string::npos &&
                    raw.find("Content-Length: 0") != std::string::npos,
                "a large response queued too long gets HTTP 503 with no body");
          if (queued != kBad) CloseSock(queued);
          for (sock_t s : hold) CloseSock(s);
          std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        {
          std::vector<sock_t> readers;
          for (uint32_t i = 0; i < 4; ++i) {
            sock_t s = OpenTcp(response_port, 0x7f000010 + i, 4096);
            if (s != kBad && SendAll(s, download_request())) readers.push_back(s);
            else if (s != kBad) CloseSock(s);
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(400));
          std::vector<size_t> reading;
          std::vector<size_t> waiting;
          for (size_t i = 0; i < readers.size(); ++i) {
            if (HasReadableData(readers[i], 50)) reading.push_back(i);
            else waiting.push_back(i);
          }
          Check(readers.size() == 4 && reading.size() == 2,
                "at most two large photo responses are in flight at once");
          for (size_t i : reading) CloseSock(readers[i]);
          bool queued_served = waiting.size() == 2;
          const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
          while (queued_served && std::chrono::steady_clock::now() < deadline) {
            queued_served = HasReadableData(readers[waiting[0]], 50) &&
                            HasReadableData(readers[waiting[1]], 50);
          }
          Check(queued_served, "large responses waiting for a send worker are served next");
          for (size_t i : waiting) CloseSock(readers[i]);
          for (size_t i : reading) readers[i] = kBad;
        }
        {
          std::vector<sock_t> slow_downloads;
          for (uint32_t address = 0; address < 3; ++address) {
            for (int i = 0; i < 3; ++i) {
              sock_t s = OpenTcp(response_port, 0x7f000020 + address, 4096);
              if (s != kBad && SendAll(s, download_request())) slow_downloads.push_back(s);
              else if (s != kBad) CloseSock(s);
            }
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(300));
          const Reply fast = HttpCall(response_port, "GET", "/status", {}, 0x7f000030);
          Check(slow_downloads.size() == 9 && fast.status == 200 &&
                    fast.body.find("\"service\":\"rmr\"") != std::string::npos,
                "small requests are answered while three addresses hold slow photo downloads");
          for (sock_t s : slow_downloads) CloseSock(s);
        }
        } else {
          for (const char* name : {
                   "a slow-reading photo response is cut short by the send rate floor",
                   "a stalled reader finishes a full photo after the rate grace",
                   "a reader at about 25 KB/s receives a full photo",
                   "one address cannot hold both large sends",
                   "a large response queued too long gets HTTP 503 with no body",
                   "at most two large photo responses are in flight at once",
                   "large responses waiting for a send worker are served next",
                   "small requests are answered while three addresses hold slow photo downloads"})
            SkipSecondLoopback(name);
        }
      }
      if (response_result.load() == -1) std::raise(SIGTERM);
      const bool response_exited = WaitExit(response_result, 5);
      StopIfStillRunning(response_result);
      response_server.join();
      Check(response_exited && response_result.load() == 0,
            "the response-check server exits 0 on SIGTERM");
    } else if (response_port != 0) {
      Check(false, "the stored ride has a photo for the response checks");
    }
  }

  // A failed ride save must not skip saving the leaderboards.
  {
    const uint16_t save_port = FreePort();
    const fs::path save_dir = root / "rmr-save-failure";
    Check(save_port != 0, "found a loopback port for the save-failure check");
    if (save_port != 0) {
      g_stop = false;
      std::string save_port_text = std::to_string(save_port);
      std::string save_dir_text = save_dir.string();
      char* save_args[] = {exe_name, port_flag, save_port_text.data(), bind_flag, bind_text.data(),
                           data_flag, save_dir_text.data()};
      std::atomic<int> save_result{-1};
      std::thread save_server([&] { save_result = larecomp_rmr_program_main(7, save_args); });
      Reply save_status;
      Check(WaitFor(save_result, save_port, "/status", &save_status) && save_status.status == 200,
            "Rate My Ride starts for the save-failure check");
      lb::Request save_lb;
      save_lb.op = lb::Op::kWrite;
      save_lb.gamertag = "Driver";
      save_lb.view = 6;
      save_lb.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 88}};
      const Reply save_lb_reply =
          HttpCall(save_port, "POST", lb::kHttpPath, lb::EncodeRequest(save_lb));
      lb::Response save_lb_response;
      Check(save_lb_reply.status == 200 &&
                lb::DecodeResponse(
                    std::vector<uint8_t>(save_lb_reply.body.begin(), save_lb_reply.body.end()),
                    save_lb_response) &&
                save_lb_response.err == lb::kOk,
            "leaderboard write succeeds before the failed ride save");
      larecomp::online::SqliteTestFailNextWrite();
      if (save_result.load() == -1) std::raise(SIGTERM);
      const bool save_stopped = WaitExit(save_result, 5);
      StopIfStillRunning(save_result);
      save_server.join();
      larecomp::online::SqliteTestClearWriteFailure();
      Check(save_stopped && save_result.load() == 1,
            "Rate My Ride reports failure when the ride database cannot be saved");
      Check(fs::exists(save_dir / "leaderboards" / "leaderboards.sqlite3"),
            "leaderboards.sqlite3 is saved after SIGTERM even when the ride save fails");
      {
        larecomp::online::SqliteDb boards_fresh;
        Check(boards_fresh.Open(save_dir / "leaderboards" / "leaderboards.sqlite3", true,
                                &error),
              "fresh connection opens leaderboards after failed ride save and SIGTERM");
        larecomp::online::SqliteStatement rating;
        bool row = false;
        Check(boards_fresh.Prepare(
                  rating,
                  "SELECT bits FROM view_cells WHERE view_id = 6 AND attr = 0xFFFE;",
                  &error) &&
                  rating.Step(&row, &error) && row && rating.ColumnInt(0) == 88,
              "leaderboard row written before the failed ride save survives shutdown");
      }
    }
  }

  // A failed legacy import refuses to start and leaves no SQLite database.
  {
    const uint16_t bad_port = FreePort();
    const fs::path bad_dir = root / "rmr-bad-import";
    fs::create_directories(bad_dir / "files");
    std::ofstream(bad_dir / "rmr.db", std::ios::binary) << "damaged";
    std::ofstream(bad_dir / "rmr.db.bak", std::ios::binary) << "damaged too";
    Check(bad_port != 0, "found a loopback port for the failed-import check");
    if (bad_port != 0) {
      g_stop = false;
      std::string bad_port_text = std::to_string(bad_port);
      std::string bad_dir_text = bad_dir.string();
      char* bad_args[] = {exe_name, port_flag, bad_port_text.data(), bind_flag, bind_text.data(),
                          data_flag, bad_dir_text.data()};
      std::atomic<int> bad_result{-1};
      std::thread bad_server([&] {
        bad_result = larecomp_rmr_program_main(7, bad_args);
      });
      Check(WaitExit(bad_result, 5) && bad_result.load() == 1,
            "Rate My Ride refuses to start after a failed legacy import");
      StopIfStillRunning(bad_result);
      bad_server.join();
      Check(!fs::exists(bad_dir / "rmr.sqlite3"),
            "failed server import leaves no SQLite file");
    }
  }

#if defined(__APPLE__)
  for (const char* name : {
           "bound the listening socket the server will inherit",
           "occupied a different port for the bind-fallback check",
           "installed inherited socket at descriptor 3",
           "Rate My Ride serves on the passed listening socket instead of binding --port",
           "Rate My Ride is still running while serving the inherited socket",
           "socket-activated Rate My Ride exits on SIGTERM",
           "socket-activated Rate My Ride exits 0 on SIGTERM",
           "socket-activated Rate My Ride logs that its socket was inherited",
           "socket-activated Rate My Ride uses --data-dir",
           "installed the IPv6 listener at descriptor 3",
           "Rate My Ride refuses an inherited IPv6 socket with exit 1",
           "socket activation clears its environment variables",
           "bound a TCP socket without listening",
           "installed the non-listening socket",
           "Rate My Ride refuses a non-listening inherited TCP socket with exit 1",
           "socket activation clears the environment after a non-listening refusal",
           "created two listeners for the extra-fd check",
           "installed two inherited TCP sockets",
           "Rate My Ride refuses an unexpected extra inherited socket with exit 1",
           "socket activation clears the environment after an extra-socket refusal",
           "created a listener for the Rate My Ride LISTEN_PID mismatch check",
           "installed the ignored Rate My Ride listener",
           "a LISTEN_PID mismatch ignores the inherited socket, binds --port and clears the env",
           "the LISTEN_PID mismatch server exits 0 on SIGTERM"})
    std::printf("SKIP: %s: systemd socket activation exists only on Linux where the servers run\n", name);
#else
  // Systemd socket activation: use the passed listening socket instead of binding.
  g_stop = false;
  const BoundListener activated = BindLoopbackTcpListener(16);
  const bool activated_ok = activated.s != kBad && activated.port != 0;
  const uint16_t activated_port = activated_ok ? activated.port : 0;
  Check(activated_port != 0, "bound the listening socket the server will inherit");
  // Occupy another port: a server that tries to bind --port fails.
  const BoundListener occupied =
      activated_ok ? BindLoopbackTcpListener(1, activated_port) : BoundListener{};
  const bool occupied_ok = occupied.s != kBad && occupied.port != 0;
  const uint16_t occupied_port = occupied_ok ? occupied.port : 0;
  Check(occupied_ok && occupied_port != activated_port,
        "occupied a different port for the bind-fallback check");
  const bool pairs_ok = activated_ok && occupied_ok && occupied_port != activated_port;
  const bool installed = pairs_ok && InstallSocketAt(3, activated.s);
  Check(installed, "installed inherited socket at descriptor 3");
  const bool activation_setup_ok = pairs_ok && installed;
  if (activation_setup_ok) {
    SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
    SetEnv("LISTEN_FDS", "1");

    const fs::path data_dir2 = root / "rmr-activated";
    std::string occupied_text = std::to_string(occupied_port);
    std::string data_text2 = data_dir2.string();
    char* args2[] = {exe_name, port_flag, occupied_text.data(), bind_flag, bind_text.data(),
                     short_data_flag, data_text2.data()};
    std::atomic<int> result2{-1};
    TestLogCapture activation_log(root / "rmr-activated.log");
    std::thread server2([&] { result2 = larecomp_rmr_program_main(7, args2); });
    Reply activated_status;
    const bool activated_ready = WaitFor(result2, activated_port, "/status", &activated_status);
    Check(activated_ready && activated_status.status == 200 &&
              activated_status.body.find("\"service\":\"rmr\"") != std::string::npos,
          "Rate My Ride serves on the passed listening socket instead of binding --port");
    Check(result2.load() == -1, "Rate My Ride is still running while serving the inherited socket");
    if (result2.load() == -1) std::raise(SIGTERM);
    Check(WaitExit(result2), "socket-activated Rate My Ride exits on SIGTERM");
    StopIfStillRunning(result2);
    server2.join();
    Check(result2.load() == 0, "socket-activated Rate My Ride exits 0 on SIGTERM");
    const std::string activated_log_text = activation_log.Finish();
    Check(activated_log_text.find("bind: inherited") != std::string::npos,
          "socket-activated Rate My Ride logs that its socket was inherited");
    Check(fs::exists(data_dir2 / "files"), "socket-activated Rate My Ride uses --data-dir");
  }
  ClearEnv("LISTEN_PID");
  ClearEnv("LISTEN_FDS");
  if (installed) CloseInheritedFd(3); else CloseSock(activated.s);
  CloseSock(occupied.s);

  {
    bool ipv6_unavailable = false;
    sock_t v6 = MakeIpv6Listener(&ipv6_unavailable);
    if (v6 == kBad && ipv6_unavailable) {
      std::printf("SKIP: IPv6 loopback (::1) is unavailable; skipping the inherited IPv6 check\n");
    } else if (v6 != kBad) {
      Check(InstallSocketAt(3, v6), "installed the IPv6 listener at descriptor 3");
      SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
      SetEnv("LISTEN_FDS", "1");
      SetEnv("LISTEN_FDNAMES", "rmr");
      std::vector<std::string> bad_args = {
          "larecomp_rmr_server", "--port", std::to_string(FreePort()),
          "--bind", "127.0.0.1", "--data-dir", (root / "rmr-v6").string()};
      std::vector<char*> bad_argv;
      for (auto& s : bad_args) bad_argv.push_back(s.data());
      std::atomic<int> bad_result{-1};
      std::thread bad_server([&] {
        bad_result = larecomp_rmr_program_main(static_cast<int>(bad_argv.size()), bad_argv.data());
      });
      Check(WaitExit(bad_result, 5) && bad_result.load() == 1,
            "Rate My Ride refuses an inherited IPv6 socket with exit 1");
      StopIfStillRunning(bad_result);
      bad_server.join();
      Check(std::getenv("LISTEN_PID") == nullptr && std::getenv("LISTEN_FDS") == nullptr &&
                std::getenv("LISTEN_FDNAMES") == nullptr,
            "socket activation clears its environment variables");
      CloseInheritedFd(3);
    } else {
      Check(false, "created an IPv6 listener for the activation check");
    }
  }
  {
    g_stop = false;
    sock_t nonlisten = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in nl_addr{};
    nl_addr.sin_family = AF_INET;
    nl_addr.sin_addr.s_addr = htonl(0x7f000001);
    const bool nl_ok = nonlisten != kBad &&
                       bind(nonlisten, reinterpret_cast<sockaddr*>(&nl_addr), sizeof(nl_addr)) == 0;
    Check(nl_ok, "bound a TCP socket without listening");
    if (nl_ok) {
      Check(InstallSocketAt(3, nonlisten), "installed the non-listening socket");
      SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
      SetEnv("LISTEN_FDS", "1");
      std::vector<std::string> nonlisten_args = {
          "larecomp_rmr_server", "--port", std::to_string(FreePort()),
          "--bind", "127.0.0.1", "--data-dir", (root / "rmr-nonlisten").string()};
      std::vector<char*> nonlisten_argv;
      for (auto& s : nonlisten_args) nonlisten_argv.push_back(s.data());
      std::atomic<int> nonlisten_result{-1};
      std::thread nonlisten_server([&] {
        nonlisten_result =
            larecomp_rmr_program_main(static_cast<int>(nonlisten_argv.size()), nonlisten_argv.data());
      });
      Check(WaitExit(nonlisten_result, 5) && nonlisten_result.load() == 1,
            "Rate My Ride refuses a non-listening inherited TCP socket with exit 1");
      StopIfStillRunning(nonlisten_result);
      nonlisten_server.join();
      Check(std::getenv("LISTEN_PID") == nullptr && std::getenv("LISTEN_FDS") == nullptr,
            "socket activation clears the environment after a non-listening refusal");
      CloseInheritedFd(3);
    } else {
      CloseSock(nonlisten);
    }
  }
  {
    uint16_t p1 = 0, p2 = 0;
    sock_t s1 = MakeIpv4Listener(&p1);
    sock_t s2 = MakeIpv4Listener(&p2);
    Check(s1 != kBad && s2 != kBad, "created two listeners for the extra-fd check");
    if (s1 != kBad && s2 != kBad) {
      Check(InstallSocketAt(3, s1) && InstallSocketAt(4, s2), "installed two inherited TCP sockets");
      SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
      SetEnv("LISTEN_FDS", "2");
      std::vector<std::string> extra_args = {
          "larecomp_rmr_server", "--port", std::to_string(FreePort()),
          "--bind", "127.0.0.1", "--data-dir", (root / "rmr-extra").string()};
      std::vector<char*> extra_argv;
      for (auto& s : extra_args) extra_argv.push_back(s.data());
      std::atomic<int> extra_result{-1};
      std::thread extra_server([&] {
        extra_result = larecomp_rmr_program_main(static_cast<int>(extra_argv.size()), extra_argv.data());
      });
      Check(WaitExit(extra_result, 5) && extra_result.load() == 1,
            "Rate My Ride refuses an unexpected extra inherited socket with exit 1");
      StopIfStillRunning(extra_result);
      extra_server.join();
      Check(std::getenv("LISTEN_PID") == nullptr && std::getenv("LISTEN_FDS") == nullptr,
            "socket activation clears the environment after an extra-socket refusal");
      CloseInheritedFd(3);
      CloseInheritedFd(4);
    } else {
      CloseSock(s1);
      CloseSock(s2);
    }
  }
  {
    uint16_t inherited_port = FreePort();
    const uint16_t bind_port = FreePort();
    sock_t inherited_listener = MakeIpv4Listener(&inherited_port);
    Check(inherited_listener != kBad && inherited_port != 0 && bind_port != 0 &&
              inherited_port != bind_port,
          "created a listener for the Rate My Ride LISTEN_PID mismatch check");
    if (inherited_listener != kBad && inherited_port != 0 && bind_port != 0 &&
        inherited_port != bind_port) {
      g_stop = false;
      Check(InstallSocketAt(3, inherited_listener), "installed the ignored Rate My Ride listener");
      SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId() + 1));
      SetEnv("LISTEN_FDS", "1");
      const fs::path bind_dir = root / "rmr-mismatch";
      std::vector<std::string> bind_args = {
          "larecomp_rmr_server", "--port", std::to_string(bind_port), "--bind", "127.0.0.1",
          "--data-dir", bind_dir.string()};
      std::vector<char*> bind_argv;
      for (auto& s : bind_args) bind_argv.push_back(s.data());
      std::atomic<int> bind_result{-1};
      std::thread bind_server([&] {
        bind_result = larecomp_rmr_program_main(static_cast<int>(bind_argv.size()), bind_argv.data());
      });
      Reply bind_status;
      const bool bind_ready = WaitFor(bind_result, bind_port, "/status", &bind_status);
      Check(bind_ready && bind_status.status == 200 &&
                std::getenv("LISTEN_PID") == nullptr && std::getenv("LISTEN_FDS") == nullptr,
            "a LISTEN_PID mismatch ignores the inherited socket, binds --port and clears the env");
      if (bind_result.load() == -1) std::raise(SIGTERM);
      const bool bind_exited = WaitExit(bind_result, 5);
      StopIfStillRunning(bind_result);
      bind_server.join();
      Check(bind_exited && bind_result.load() == 0,
            "the LISTEN_PID mismatch server exits 0 on SIGTERM");
      ClearEnv("LISTEN_PID");
      ClearEnv("LISTEN_FDS");
      CloseInheritedFd(3);
    } else {
      CloseSock(inherited_listener);
    }
  }
#endif

  fs::remove_all(root);
  state->finished = true;
  std::printf("Rate My Ride server: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}

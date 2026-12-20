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
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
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
#include "identity_registry.h"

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

void ResetMaster() {
  g_stop = false;
  g_accept_announce_from = 0;
  std::lock_guard<std::mutex> lk(g_mtx);
  g_listed.clear();
  g_pending.clear();
  g_to_resolve.clear();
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
  socket_t tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (tcp == kBad) return 0;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(0x7f000001);
  if (bind(tcp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    CloseSock(tcp);
    return 0;
  }
  socklen_t len = sizeof(addr);
  if (getsockname(tcp, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    CloseSock(tcp);
    return 0;
  }
  socket_t udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  const bool ok = udp != kBad && bind(udp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
  CloseSock(udp);
  CloseSock(tcp);
  return ok ? ntohs(addr.sin_port) : 0;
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
  char* args[] = {exe_name, port_flag, port_text.data(), bind_flag, bind_text.data(),
                  data_flag, data_text.data(), limit_flag, limit_text.data()};
  std::atomic<int> result{-1};
  g_stop = false;
  std::thread server([&] { result = larecomp_master_program_main(9, args); });

  Reply status;
  const bool ready = WaitFor(result, port, "/status", &status);
  Check(ready && status.status == 200, "master answers GET /status on loopback");
  Check(status.content_type.find("application/json") != std::string::npos,
        "master /status is JSON");
  Check(status.body.find("\"service\":\"master\"") != std::string::npos,
        "master /status names its service");
  Check(status.body.find("\"version\":\"" +
                         std::string(larecomp::online::kServerVersion) + "\"") != std::string::npos,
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
  const fs::path db_path = data_dir / "identity_db.txt";
  Check(fs::exists(db_path), "identity_db.txt is written under --data-dir");
  {
    std::ifstream in(db_path, std::ios::binary);
    std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Check(contents.rfind("# larecomp nick registry v1\n", 0) == 0,
          "the registry database starts with its version header");
  }
  const Reply status_after_claim = HttpCall(port, "GET", "/status");
  Check(status_after_claim.body.find("\"nicks\":1") != std::string::npos,
        "/status reports the registered nick count");
  uint8_t seed2[32] = {8};
  const id::KeyPair second_player = id::KeyPairFromSeed(seed2);
  const Reply second_claim = HttpCall(port, "POST", id::kMasterPath, ClaimRequest(second_player, "Second"));
  Check(second_claim.status == 200 && second_claim.body.find("status=rate_limited\n") != std::string::npos,
        "--registrations-per-ip-per-day limits a second new nick from the same IP");

  // /status refuses a non-loopback peer.
  const fs::path fake_dir = root / "fake-registry";
  fs::create_directories(fake_dir);
  id::Registry fake_registry;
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
  std::raise(SIGTERM);
  Check(WaitExit(result), "master exits on SIGTERM");
  server.join();
  Check(result.load() == 0, "master exits 0 on SIGTERM");
  Check(!HttpCall(port, "GET", "/status").ok, "master stops listening after SIGTERM");
  {
    id::Registry reopened;
    id::RegistryConfig reopen_config;
    reopen_config.dir = data_dir.string() + "/";
    Check(reopened.Open(reopen_config, &error) && reopened.size() == 1,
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
    std::raise(SIGTERM);
    Check(WaitExit(allow_result), "master with announce allowlist exits on SIGTERM");
    allow_server.join();
    Check(allow_result.load() == 0, "master with announce allowlist exits 0");
    CloseSock(target);
    CloseSock(sender);
    fs::remove_all(allow_dir);
  }

  // Systemd socket activation: use the passed TCP and UDP sockets instead of binding.
  ResetMaster();
  socket_t tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  socket_t udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  sockaddr_in activated_addr{};
  activated_addr.sin_family = AF_INET;
  activated_addr.sin_addr.s_addr = htonl(0x7f000001);
  bool activated_ok = tcp != kBad && udp != kBad &&
                      bind(tcp, reinterpret_cast<sockaddr*>(&activated_addr), sizeof(activated_addr)) == 0 &&
                      listen(tcp, 16) == 0;
  socklen_t activated_len = sizeof(activated_addr);
  activated_ok = activated_ok &&
                 getsockname(tcp, reinterpret_cast<sockaddr*>(&activated_addr), &activated_len) == 0 &&
                 bind(udp, reinterpret_cast<sockaddr*>(&activated_addr), sizeof(activated_addr)) == 0;
  const uint16_t activated_port = activated_ok ? ntohs(activated_addr.sin_port) : 0;
  Check(activated_port != 0, "bound the sockets the server will inherit");
  // Occupy another port for both protocols: a server that tries to bind it fails.
  socket_t occupied_tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  socket_t occupied_udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  sockaddr_in occupied_addr{};
  occupied_addr.sin_family = AF_INET;
  occupied_addr.sin_addr.s_addr = htonl(0x7f000001);
  bool occupied_ok = occupied_tcp != kBad &&
                     bind(occupied_tcp, reinterpret_cast<sockaddr*>(&occupied_addr), sizeof(occupied_addr)) == 0 &&
                     listen(occupied_tcp, 1) == 0;
  socklen_t occupied_len = sizeof(occupied_addr);
  occupied_ok = occupied_ok &&
                getsockname(occupied_tcp, reinterpret_cast<sockaddr*>(&occupied_addr), &occupied_len) == 0 &&
                occupied_udp != kBad &&
                bind(occupied_udp, reinterpret_cast<sockaddr*>(&occupied_addr), sizeof(occupied_addr)) == 0;
  const uint16_t occupied_port = occupied_ok ? ntohs(occupied_addr.sin_port) : 0;
  Check(occupied_ok && occupied_port != activated_port,
        "occupied a different port for the bind-fallback check");
  const bool installed = activated_ok && InstallSocketAt(3, tcp) && InstallSocketAt(4, udp);
  Check(installed, "installed inherited sockets at descriptors 3 and 4");
  SetEnv("LISTEN_PID", std::to_string(larecomp::online::CurrentProcessId()));
  SetEnv("LISTEN_FDS", "2");

  const fs::path data_dir2 = root / "master-activated";
  std::string occupied_text = std::to_string(occupied_port);
  std::string data_text2 = data_dir2.string();
  char* args2[] = {exe_name, port_flag, occupied_text.data(), bind_flag, bind_text.data(),
                   data_flag, data_text2.data()};
  std::atomic<int> result2{-1};
  std::thread server2([&] { result2 = larecomp_master_program_main(7, args2); });
  Reply activated_status;
  const bool activated_ready = WaitFor(result2, activated_port, "/status", &activated_status);
  Check(activated_ready && activated_status.status == 200 &&
            activated_status.body.find("\"service\":\"master\"") != std::string::npos,
        "master serves on the passed listening socket instead of binding --port");
  Check(result2.load() == -1, "master is still running while serving the inherited socket");
  std::raise(SIGTERM);
  Check(WaitExit(result2), "socket-activated master exits on SIGTERM");
  server2.join();
  Check(result2.load() == 0, "socket-activated master exits 0 on SIGTERM");
  ClearEnv("LISTEN_PID");
  ClearEnv("LISTEN_FDS");
  if (occupied_ok) {
    CloseSock(occupied_tcp);
    CloseSock(occupied_udp);
  }
  Check(fs::exists(data_dir2 / "identity_master.key"),
        "socket-activated master uses --data-dir");

  fs::remove_all(root);
  state->finished = true;
  std::printf("master server: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}

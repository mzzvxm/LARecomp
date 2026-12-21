//
// larecomp_rmr_server: the shared Rate My Ride and leaderboards server.
//
// Run it on the same machine as the online relay. Players with online enabled
// (mcla_online_enable) reach it at the relay's address on TCP 31002, so they
// rate and buy each other's rides; players without a server fall back to a
// local store on their own machine.
//
//   larecomp_rmr_server [--port 31002] [--bind <ip>] [--data <dir>]
//
// <dir> (default: rmr_data next to the executable) holds rmr.sqlite3 plus the
// uploaded files, and survives restarts. (A legacy rmr.db is imported on the
// first start.) Open TCP 31002 inbound on the host's firewall, exactly like
// UDP 31000 for the relay.
//
// It listens on every interface unless --bind <ip> (or LARECOMP_BIND in the
// environment) names one local IPv4 address: --bind 127.0.0.1 keeps it on this
// machine (the local test trio; nothing reaches it from the network, Windows
// Firewall stays quiet).
//
// GET  /rmr/v1  -> plain-text status (handy from a browser)
// POST /rmr/v1  -> one game request (binary, see rmr_protocol.h)
// GET  /lb/v1   -> leaderboards status
// POST /lb/v1   -> one leaderboard request (binary, see leaderboards/lb_protocol.h)
//
// The leaderboards live in <dir>/leaderboards/leaderboards.sqlite3 and the
// tournament weeks/awards in <dir>/tournament.sqlite3 (legacy .db/.txt files
// are imported on first start).
//

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>

#include "../bind_address.h"
#include "../leaderboards/lb_protocol.h"
#include "../leaderboards/lb_store.h"
#include "../log_address.h"
#include "../server_status.h"
#include "../server_version.h"
#include "rmr_net.h"
#include "rmr_protocol.h"
#include "rmr_store.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include "../socket_activation.h"

namespace {

std::atomic<bool> g_stop{false};

void OnSignal(int) { g_stop.store(true); }

bool ParseByteBudget(const char* text, size_t* out) {
  if (!text || !*text) return false;
  char* end = nullptr;
  errno = 0;
  const unsigned long long value = std::strtoull(text, &end, 10);
  if (errno != 0 || !end || *end != '\0' || value < 1 || value > 1024ull * 1024 * 1024)
    return false;
  *out = static_cast<size_t>(value);
  return true;
}

void Log(const std::string& msg) {
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  char stamp[32];
  const std::time_t t = std::time(nullptr);
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &t);
#else
  localtime_r(&t, &local);
#endif
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
  std::printf("[%s] %s\n", stamp, msg.c_str());
  std::fflush(stdout);
}

std::filesystem::path ExeDir(const char* argv0) {
#if defined(_WIN32)
  wchar_t buf[MAX_PATH];
  const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n > 0 && n < MAX_PATH) return std::filesystem::path(buf).parent_path();
#endif
  std::error_code ec;
  auto p = std::filesystem::absolute(argv0, ec);
  return ec ? std::filesystem::current_path() : p.parent_path();
}

void HandleRmrHttp(const rmr::net::HttpRequest& req, rmr::net::HttpResponse& resp,
                   rmr::Store& store, lb::Store& boards, bool log_full_addresses,
                   int64_t started) {
  std::string path = req.path;
  if (const size_t q = path.find('?'); q != std::string::npos) path.resize(q);
  if (path == "/status") {
    if (!larecomp::online::IsLoopbackPeer(req.peer)) {
      resp.status = 404;
      resp.content_type = "text/plain; charset=utf-8";
      const std::string text = "not found\n";
      resp.body.assign(text.begin(), text.end());
      return;
    }
    if (req.method != "GET") {
      resp.status = 405;
      resp.content_type = "text/plain; charset=utf-8";
      const std::string text = "method not allowed\n";
      resp.body.assign(text.begin(), text.end());
      return;
    }
    resp.content_type = "application/json";
    const std::string json =
        "{\"service\":\"rmr\",\"version\":" +
        larecomp::online::JsonString(larecomp::online::kServerVersion) +
        ",\"started\":" + std::to_string(started) +
        ",\"pid\":" + std::to_string(larecomp::online::CurrentProcessId()) +
        ",\"rides\":" + std::to_string(store.record_count()) +
        ",\"leaderboards\":" + larecomp::online::JsonString(boards.Summary()) + "}\n";
    resp.body.assign(json.begin(), json.end());
    return;
  }
  if (path == lb::kHttpPath) {
    if (req.method == "GET") {
      const std::string text = "Leaderboards: " + boards.Summary() + "\n";
      resp.content_type = "text/plain; charset=utf-8";
      resp.body.assign(text.begin(), text.end());
      return;
    }
    if (req.method != "POST") {
      resp.status = 405;
      return;
    }
    std::string line;
    resp.body = boards.HandleWire(req.body, &line);
    Log(larecomp::online::LogAddress(req.peer, log_full_addresses) + "  lb " + line);
    return;
  }
  if (path != rmr::kHttpPath) {
    resp.status = 404;
    return;
  }
  if (req.method == "GET") {
    const std::string text = "Rate My Ride server: " + store.Summary() + "\n";
    resp.content_type = "text/plain; charset=utf-8";
    resp.body.assign(text.begin(), text.end());
    return;
  }
  if (req.method != "POST") {
    resp.status = 405;
    return;
  }
  std::string line;
  resp.body = store.HandleWire(req.body, &line);
  Log(larecomp::online::LogAddress(req.peer, log_full_addresses) + "  " + line);
}

}  // namespace

int main(int argc, char** argv) {
  uint16_t port = rmr::kDefaultPort;
  const char* bind_option = nullptr;
  bool log_full_addresses = false;
  size_t http_per_ip = 4;
  size_t http_body_budget = rmr::net::kServerBodyBudgetBytes;
  std::filesystem::path data = ExeDir(argv[0]) / "rmr_data";

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if ((arg == "--port" || arg == "-p") && i + 1 < argc) {
      const int p = std::atoi(argv[++i]);
      if (p <= 0 || p > 65535) {
        std::fprintf(stderr, "invalid port '%s'\n", argv[i]);
        return 2;
      }
      port = static_cast<uint16_t>(p);
    } else if (arg == "--bind" && i + 1 < argc) {
      bind_option = argv[++i];
    } else if (arg.rfind("--bind=", 0) == 0) {
      bind_option = argv[i] + 7;
    } else if ((arg == "--data" || arg == "-d") && i + 1 < argc) {
      data = argv[++i];
    } else if (arg == "--data-dir" && i + 1 < argc) {
      data = argv[++i];
    } else if (arg.rfind("--data-dir=", 0) == 0) {
      data = arg.substr(11);
    } else if (arg == "--log-full-addresses") {
      log_full_addresses = true;
    } else if (arg == "--http-per-ip" && i + 1 < argc) {
      char* end = nullptr;
      const long n = std::strtol(argv[++i], &end, 10);
      if (!*argv[i] || *end || n < 1 || n > 32) {
        std::fprintf(stderr, "invalid HTTP per-IP limit '%s' (use 1 to 32)\n", argv[i]);
        return 2;
      }
      http_per_ip = static_cast<size_t>(n);
    } else if (arg == "--http-body-budget" || arg.rfind("--http-body-budget=", 0) == 0) {
      const char* value = arg.find('=') != std::string::npos ? arg.c_str() + arg.find('=') + 1
                                                              : (i + 1 < argc ? argv[++i] : nullptr);
      if (!ParseByteBudget(value, &http_body_budget)) {
        std::fprintf(stderr, "invalid --http-body-budget\n");
        return 2;
      }
    } else if (arg == "--help" || arg == "-h") {
      std::printf("usage: %s [--port %u] [--bind <ip>] [--data-dir <dir>] [--http-per-ip 4] [--http-body-budget 67108864] [--log-full-addresses]\n", argv[0], rmr::kDefaultPort);
      std::printf("--data <dir> is accepted as an alias of --data-dir.\n");
      std::printf("Client addresses are masked by default; --log-full-addresses enables full logging.\n");
      return 0;
    } else {
      std::fprintf(stderr, "unknown argument '%s' (try --help)\n", arg.c_str());
      return 2;
    }
  }

  larecomp::online::BindAddress bind_to;
  std::string error;
  if (!larecomp::online::ResolveBindAddress(bind_option, &bind_to, &error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 2;
  }

  std::signal(SIGINT, OnSignal);
  std::signal(SIGTERM, OnSignal);

  rmr::Store store(data);
  if (!store.Open(&error)) {
    std::fprintf(stderr, "cannot open the ride database: %s\n", error.c_str());
    return 1;
  }
  lb::Store boards(data / "leaderboards");
  if (!boards.Open(&error)) {
    std::fprintf(stderr, "cannot open the leaderboards: %s\n", error.c_str());
    return 1;
  }
  store.AttachBoards(&boards);
  boards.AttachOwnerTokenCheck(
      [&store](uint64_t owner, const rmr::Token& token, bool legacy_row,
               std::string* log) {
        return store.VerifyOwnerToken(owner, token, legacy_row, log);
      });
  const int64_t started = static_cast<int64_t>(std::time(nullptr));
  auto handler = [&](const rmr::net::HttpRequest& req, rmr::net::HttpResponse& resp) {
    HandleRmrHttp(req, resp, store, boards, log_full_addresses, started);
  };

  larecomp::online::ActivatedSocket activated = larecomp::online::kNoActivatedSocket;
  const larecomp::online::ActivatedSockets inherited = larecomp::online::InheritedListenSockets();
  uint16_t bound_port = port;
  if (inherited.requested) {
    if (!inherited.error.empty()) {
      std::fprintf(stderr, "socket activation: %s\n", inherited.error.c_str());
      return 1;
    }
    for (const auto s : inherited.sockets) {
      if (!larecomp::online::ActivatedSocketIsIpv4(s)) {
        std::fprintf(stderr, "socket activation: inherited socket is not IPv4\n");
        return 1;
      }
      if (!larecomp::online::ActivatedSocketIsListeningTcp(s)) {
        std::fprintf(stderr, "socket activation: expected a listening TCP socket\n");
        return 1;
      }
      if (activated != larecomp::online::kNoActivatedSocket) {
        std::fprintf(stderr, "socket activation: expected one TCP socket\n");
        return 1;
      }
      activated = s;
      sockaddr_in bound{};
      socklen_t bound_len = sizeof(bound);
      if (getsockname(activated, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0)
        bound_port = ntohs(bound.sin_port);
    }
    if (activated == larecomp::online::kNoActivatedSocket) {
      std::fprintf(stderr, "socket activation: no TCP socket passed\n");
      return 1;
    }
    Log("socket activation: using inherited TCP socket");
  }
  Log(std::string("Rate My Ride server ") + larecomp::online::kServerVersion +
      " on TCP " + std::to_string(bound_port) + ", data in " + data.string());
  if (inherited.requested)
    Log("bind: inherited TCP socket from socket activation");
  else
    Log("bind: " + bind_to.text + (bind_to.any ? " (every interface)" : bind_to.loopback ? " (this machine only)" : "") +
        ", from " + bind_to.source);
  Log(store.Summary());
  Log(boards.Summary());

  const bool served = activated != larecomp::online::kNoActivatedSocket
      ? rmr::net::ServeOnSocket(static_cast<std::intptr_t>(activated), handler, g_stop,
                                &error, http_per_ip, rmr::net::kServerReadTimeoutMs,
                                rmr::kMaxServerRequestBytes, http_body_budget)
      : rmr::net::Serve(port, handler, g_stop, &error, bind_to.host_order, http_per_ip,
                        rmr::net::kServerReadTimeoutMs, rmr::kMaxServerRequestBytes,
                        http_body_budget);
  if (!served) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 1;
  }
  const bool store_saved = store.SaveNow();
  const bool boards_saved = boards.SaveNow();
  if (!store_saved) std::fprintf(stderr, "cannot save the ride database on shutdown\n");
  if (!boards_saved) std::fprintf(stderr, "cannot save the leaderboards on shutdown\n");
  const bool saved = store_saved && boards_saved;
  Log("stopped (" + store.Summary() + "; " + boards.Summary() + ")");
  return saved ? 0 : 1;
}

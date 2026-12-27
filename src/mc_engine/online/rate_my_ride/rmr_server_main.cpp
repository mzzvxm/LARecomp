//
// larecomp_rmr_server: the shared Rate My Ride and leaderboards server.
//
// Run it on the same machine as the online relay. Players with online enabled
// (mcla_online_enable) reach it at the relay's address on TCP 31002, so they
// rate and buy each other's rides; players without a server fall back to a
// local store on their own machine.
//
//   larecomp_rmr_server [--port 31002] [--bind <ip>] [--data <dir>]
//                       [--max-rides 10000] [--max-ride-bytes 2147483648]
//                       [--new-rides-per-address-per-day 20]
//                       [--writes-per-address-per-day 50]
//                       [--ratings-per-address-per-day 500]
//                       [--quota-alert-percent 85]
//                       [--max-lb-views 1024] [--max-lb-rows 200000]
//                       [--max-lb-bytes 67108864]
//                       [--new-lb-rows-per-address-per-day 500]
//                       [--admin-key-file <path>] [--admin-audit-log <path>]
//                       [--bans-file <path>]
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
// Limits default to 2 GiB / 10,000 rides, 20 new rides, 50 writes and 500
// ratings/purchases per address per UTC day, 1024 leaderboard views / 200,000
// rows / 64 MiB / 500 new rows per address per UTC day, with an alert at 85%
// of a cap and no automatic deletion. The loopback-only admin endpoint is
// POST/GET /admin/v1?action=... with the admin key in the X-Admin-Key request
// header (constant-time compare): delete-ride / restore-ride with id=<hex>;
// delete-row / restore-row with view=<id>&owner=<hex>; clear-pin with
// owner=<hex>; key-hex with owner=<hex> (the pinned token key hex is in the
// reply and the admin audit log, never the service log). The key defaults to
// <dir>/rmr_admin.key and can be moved with --admin-key-file; admin actions
// append to <dir>/rmr_admin_audit.log or --admin-audit-log (each line starts
// with a UTC timestamp). Admin actions are refused with 500 when the audit
// path cannot be prepared, or report "action applied, audit write failed"
// with 500 if the append fails after the change. Owner bans hide that owner's
// rides like ride bans. Leaderboard writes use the separate leaderboard_write
// limiter class (5/s, burst 256); --rate-<class>-per-sec 0 disables a class.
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
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "../../decals/decal_server.h"
#include "../bind_address.h"
#include "../leaderboards/lb_protocol.h"
#include "../leaderboards/lb_store.h"
#include "../log_address.h"
#include "../log_writer.h"
#include "../relay_server/relay_admin_key.h"
#include "../server_abuse/server_abuse.h"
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

bool ParseU64(const char* text, uint64_t* out) {
  if (!text || !*text) return false;
  if (text[0] == '-' || text[0] == '+') return false;
  char* end = nullptr;
  errno = 0;
  const unsigned long long value = std::strtoull(text, &end, 10);
  if (errno != 0 || !end || *end != '\0' || end == text) return false;
  if (out) *out = static_cast<uint64_t>(value);
  return true;
}

bool ParseNonNegDouble(const char* text, double* out) {
  if (!text || !*text || text[0] == '-' || text[0] == '+') return false;
  char* end = nullptr;
  errno = 0;
  const double value = std::strtod(text, &end);
  if (errno != 0 || !end || *end != '\0' || end == text || !(value >= 0.0) ||
      value > 1.0e9)
    return false;
  if (out) *out = value;
  return true;
}

bool BucketClassByName(const std::string& name, larecomp::online::abuse::BucketClass* out) {
  namespace ab = larecomp::online::abuse;
  for (size_t i = 0; i < static_cast<size_t>(ab::BucketClass::kCount); ++i) {
    const auto cls = static_cast<ab::BucketClass>(i);
    if (name == ab::BucketClassName(cls)) {
      if (out) *out = cls;
      return true;
    }
  }
  return false;
}

std::string QueryParam(const std::string& query, const std::string& name) {
  size_t pos = 0;
  while (pos <= query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string part = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
    const size_t eq = part.find('=');
    if (part.substr(0, eq) == name) return eq == std::string::npos ? "" : part.substr(eq + 1);
    if (amp == std::string::npos) break;
    pos = amp + 1;
  }
  return {};
}

bool ParseHexU64(const std::string& text, uint64_t* out) {
  std::string s = text;
  if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) s = s.substr(2);
  if (s.empty() || s.size() > 16) return false;
  uint64_t value = 0;
  for (char c : s) {
    unsigned digit = 0;
    if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
    else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
    else return false;
    value = (value << 4) | digit;
  }
  if (out) *out = value;
  return true;
}

std::string LowerAscii(std::string text) {
  for (char& c : text)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return text;
}

std::string TrimSpace(std::string text) {
  size_t a = 0, b = text.size();
  while (a < b && (text[a] == ' ' || text[a] == '\t' || text[a] == '\r' || text[a] == '\n')) ++a;
  while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\t' || text[b - 1] == '\r' ||
                   text[b - 1] == '\n'))
    --b;
  return text.substr(a, b - a);
}

bool HeaderValue(const rmr::net::HttpRequest& req, const char* name, std::string* out) {
  const std::string wanted = LowerAscii(name);
  for (const auto& [header, value] : req.headers) {
    if (LowerAscii(header) == wanted) {
      if (out) *out = TrimSpace(value);
      return true;
    }
  }
  return false;
}

std::string PercentText(uint64_t value, uint64_t cap) {
  if (!cap) return "0";
  return std::to_string((value * 100 + cap / 2) / cap);
}

larecomp::online::abuse::LimiterOptions DefaultRmrAbuseOptions() {
  namespace ab = larecomp::online::abuse;
  ab::LimiterOptions options;
  options.max_buckets = 8192;
  options.bucket_idle_ms = 600'000;
  options.scope_scale[static_cast<size_t>(ab::BucketScope::kAddress)] = 1.0;
  options.scope_scale[static_cast<size_t>(ab::BucketScope::kNetwork)] = 8.0;
  options.scope_scale[static_cast<size_t>(ab::BucketScope::kOwner)] = 1.0;
  options.scope_scale[static_cast<size_t>(ab::BucketScope::kKey)] = 1.0;
  options.scope_scale[static_cast<size_t>(ab::BucketScope::kGlobal)] = 1.0;
  options.policies[static_cast<size_t>(ab::BucketClass::kRead)] = {20.0, 40.0, true, 0.5, 0.25};
  options.policies[static_cast<size_t>(ab::BucketClass::kWrite)] = {5.0, 10.0, true, 0.5, 0.25};
  options.policies[static_cast<size_t>(ab::BucketClass::kUpload)] = {2.0, 4.0, true, 0.5, 0.25};
  options.policies[static_cast<size_t>(ab::BucketClass::kDownload)] = {10.0, 20.0, true, 0.5, 0.25};
  options.policies[static_cast<size_t>(ab::BucketClass::kRate)] = {10.0, 20.0, true, 0.5, 0.25};
  options.policies[static_cast<size_t>(ab::BucketClass::kLeaderboardWrite)] = {
      5.0, 256.0, true, 0.5, 0.25};
  options.policies[static_cast<size_t>(ab::BucketClass::kControl)] = {5.0, 10.0, true, 0.5, 0.25};
  return options;
}

struct AbuseRuntime {
  larecomp::online::abuse::Limiter limiter;
  larecomp::online::abuse::BanListReloader bans;
  larecomp::online::abuse::RateLimitedLog log;
  larecomp::online::abuse::Counters counters;

  AbuseRuntime(larecomp::online::abuse::LimiterOptions options = DefaultRmrAbuseOptions(),
               std::filesystem::path bans_path = {},
               larecomp::online::abuse::Clock limiter_clock = {},
               larecomp::online::abuse::Clock bans_clock = {},
               larecomp::online::abuse::BanFileReader ban_reader = {},
               std::function<void(const std::string&)> ban_logger = {})
      : limiter(std::move(options), limiter_clock),
        bans(std::move(bans_path),
             bans_clock ? std::move(bans_clock) : larecomp::online::abuse::UnixClock(), {},
             std::move(ban_reader), std::move(ban_logger)),
        log(1024, 5000, limiter_clock) {}
};

larecomp::online::abuse::BucketClass RmrClassForOp(rmr::Op op) {
  namespace ab = larecomp::online::abuse;
  ab::BucketClass cls = ab::BucketClass::kRead;
  switch (op) {
    case rmr::Op::kUpload:
    case rmr::Op::kOverwrite:
      cls = ab::BucketClass::kUpload;
      break;
    case rmr::Op::kUserData:
      cls = ab::BucketClass::kWrite;
      break;
    case rmr::Op::kRate:
      cls = ab::BucketClass::kRate;
      break;
    case rmr::Op::kDownload:
      cls = ab::BucketClass::kDownload;
      break;
    default:
      cls = ab::BucketClass::kRead;
      break;
  }
  return cls;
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
  larecomp::online::WriteLog("[" + std::string(stamp) + "] " + msg + "\n");
}

std::string UtcTimestamp() {
  char stamp[32];
  const std::time_t now = std::time(nullptr);
  std::tm utc{};
#if defined(_WIN32)
  gmtime_s(&utc, &now);
#else
  gmtime_r(&now, &utc);
#endif
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
  return stamp;
}

bool PrepareAdminAuditDirectory(const std::filesystem::path& path) {
  if (path.empty()) return true;
  std::error_code ec;
  const std::filesystem::path parent = path.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec || !std::filesystem::is_directory(parent, ec) || ec) return false;
  }
  return true;
}

bool EnsureAdminAuditWritable(const std::filesystem::path& path) {
  if (!PrepareAdminAuditDirectory(path)) return false;
  if (path.empty()) return true;
  std::ofstream out(path, std::ios::binary | std::ios::app);
  return static_cast<bool>(out);
}

#ifdef LARECOMP_SQLITE_TEST
// Test-only seam: makes the append after the preflight fail, as when the disk
// fills between the preflight and the audit line write.
bool& TestAdminAuditAppendFailure() {
  static bool fail = false;
  return fail;
}
#endif

bool AppendAdminAudit(const std::filesystem::path& path, const std::string& line) {
  if (path.empty()) return true;
#ifdef LARECOMP_SQLITE_TEST
  if (TestAdminAuditAppendFailure()) return false;
#endif
  if (!PrepareAdminAuditDirectory(path)) return false;
  std::ofstream out(path, std::ios::binary | std::ios::app);
  if (!out) return false;
  out << UtcTimestamp() << " " << line << "\n";
  out.flush();
  return static_cast<bool>(out);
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
                   int64_t started, const std::string& admin_key, AbuseRuntime& abuse,
                   const std::filesystem::path& admin_audit_log,
                   larecomp::decals::net::Store* decals = nullptr) {
  std::string path = req.path;
  std::string query;
  if (const size_t q = path.find('?'); q != std::string::npos) {
    query = path.substr(q + 1);
    path.resize(q);
  }
  abuse.bans.MaybeReload();
  if (path == "/admin/v1") {
    auto plain = [&](int status, const std::string& text) {
      resp.status = status;
      resp.content_type = "text/plain; charset=utf-8";
      resp.body.assign(text.begin(), text.end());
    };
    if (!larecomp::online::IsLoopbackPeer(req.peer)) {
      plain(404, "not found\n");
      return;
    }
    if (req.method != "POST" && req.method != "GET") {
      plain(405, "method not allowed\n");
      return;
    }
    std::string supplied_key;
    if (admin_key.empty() || !HeaderValue(req, "X-Admin-Key", &supplied_key) ||
        !larecomp::online::ConstantTimeEqual(supplied_key, admin_key)) {
      plain(403, "forbidden\n");
      return;
    }
    const std::string action = QueryParam(query, "action");
    if (!EnsureAdminAuditWritable(admin_audit_log)) {
      const std::string error = "admin audit log is not writable";
      Log("admin " + action + " refused: " + error);
      resp.status = 500;
      resp.content_type = "application/json";
      const std::string body = "{\"ok\":false,\"error\":" +
                               larecomp::online::JsonString(error) + "}\n";
      resp.body.assign(body.begin(), body.end());
      return;
    }
    bool ok = false;
    std::string detail;
    std::string key_hex;
    std::string audit_owner;
    int status = 200;
    if (action == "delete-ride" || action == "restore-ride") {
      uint64_t id = 0;
      if (!ParseHexU64(QueryParam(query, "id"), &id) || id > 0xFFFFFFFFull ||
          !rmr::IsRmrId(static_cast<uint32_t>(id))) {
        plain(400, "bad ride id\n");
        return;
      }
      ok = action == "delete-ride" ? store.AdminDeleteRide(static_cast<uint32_t>(id), &detail)
                                   : store.AdminRestoreRide(static_cast<uint32_t>(id), &detail);
    } else if (action == "clear-pin") {
      uint64_t owner = 0;
      if (!ParseHexU64(QueryParam(query, "owner"), &owner)) {
        plain(400, "bad pin owner\n");
        return;
      }
      ok = store.AdminClearPin(owner, &detail);
    } else if (action == "key-hex") {
      uint64_t owner = 0;
      if (!ParseHexU64(QueryParam(query, "owner"), &owner)) {
        plain(400, "bad key-hex owner\n");
        return;
      }
      audit_owner = QueryParam(query, "owner");
      ok = store.AdminPinKeyHex(owner, &key_hex, &detail);
    } else if (action == "delete-row" || action == "restore-row") {
      uint64_t view = 0, owner = 0;
      if (!ParseU64(QueryParam(query, "view").c_str(), &view) || view == 0 ||
          view > 0xFFFF || !ParseHexU64(QueryParam(query, "owner"), &owner)) {
        plain(400, "bad row view or owner\n");
        return;
      }
      ok = action == "delete-row"
          ? boards.AdminDeleteRow(static_cast<uint32_t>(view), owner, &detail)
          : boards.AdminRestoreRow(static_cast<uint32_t>(view), owner, &detail);
    } else if (decals && (action == "block-decal" || action == "unblock-decal")) {
      larecomp::decals::Hash hash{};
      if (!larecomp::decals::FromHex(QueryParam(query, "decal"), hash)) {
        plain(400, "bad decal\n");
        return;
      }
      ok = action == "block-decal" ? decals->AdminBlock(hash, &detail)
                                   : decals->AdminUnblock(hash, &detail);
    } else if (decals && action == "decal-uploads") {
      const std::string until = QueryParam(query, "until");
      uint64_t owner = 0, when = 0;
      if (!ParseHexU64(QueryParam(query, "owner"), &owner) ||
          (until != "forever" && (!ParseU64(until.c_str(), &when) || when > 0xFFFFFFFFull))) {
        plain(400, "bad owner or until\n");
        return;
      }
      ok = decals->AdminUploads(owner, until == "forever" ? larecomp::decals::net::Store::kForever
                                                          : static_cast<int64_t>(when), &detail);
    } else if (decals && action == "decal-reports") {
      const std::string body = "{\"ok\":true,\"reports\":" + decals->AdminReports(100) + "}\n";
      resp.content_type = "application/json";
      resp.body.assign(body.begin(), body.end());
      return;
    } else if (decals && action == "decal-picture") {
      larecomp::decals::Hash hash{};
      if (!larecomp::decals::FromHex(QueryParam(query, "decal"), hash)) {
        plain(400, "bad decal\n");
      } else if (decals->AdminPicture(hash, resp.body)) {
        resp.content_type = "application/octet-stream";
      } else {
        resp.body.clear();
        plain(404, "decal not found\n");
      }
      return;
    } else {
      plain(400, "bad action\n");
      return;
    }
    if (!ok) {
      if (detail.find("not found") != std::string::npos) status = 404;
      else if (detail.find("quota") != std::string::npos ||
               detail.find("already") != std::string::npos ||
               detail.find("has no key hex") != std::string::npos) status = 409;
      else status = 400;
    }
    const bool audit_ok = AppendAdminAudit(
        admin_audit_log, "admin " + action + " " + (ok ? "ok" : "refused") + ": " + detail);
    if (!audit_ok) {
      const bool applied = ok && action != "key-hex";
      key_hex.clear();
      ok = false;
      status = 500;
      detail = applied ? "action applied, audit write failed" : "admin audit log write failed";
      if (applied) {
        Log("admin " + action + " applied, audit write failed: " + admin_audit_log.string());
      } else {
        Log("admin " + action + " failed: admin audit log write failed: " +
            admin_audit_log.string());
      }
    } else {
      const std::string service_detail =
          action == "key-hex" && ok ? "owner pin " + audit_owner : detail;
      Log("admin " + action + " " + (ok ? "ok" : "refused") + ": " + service_detail);
    }
    resp.status = status;
    resp.content_type = "application/json";
    std::string json;
    if (ok) {
      json = "{\"ok\":true,\"detail\":" + larecomp::online::JsonString(detail);
      if (!key_hex.empty()) json += ",\"key\":" + larecomp::online::JsonString(key_hex);
      json += "}\n";
    } else {
      json = "{\"ok\":false,\"error\":" + larecomp::online::JsonString(detail) + "}\n";
    }
    resp.body.assign(json.begin(), json.end());
    return;
  }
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
    const rmr::Store::Usage rusage = store.usage();
    const lb::Store::Usage lusage = boards.usage();
    const std::string json =
        "{\"service\":\"rmr\",\"version\":" +
        larecomp::online::JsonString(larecomp::online::kServerVersion) +
        ",\"started\":" + std::to_string(started) +
        ",\"pid\":" + std::to_string(larecomp::online::CurrentProcessId()) +
        ",\"rides\":" + std::to_string(rusage.rides) +
        ",\"ride_bytes\":" + std::to_string(rusage.ride_bytes) +
        ",\"max_rides\":" + std::to_string(rusage.max_rides) +
        ",\"max_ride_bytes\":" + std::to_string(rusage.max_ride_bytes) +
        ",\"rides_percent\":" + PercentText(rusage.rides, rusage.max_rides) +
        ",\"ride_bytes_percent\":" + PercentText(rusage.ride_bytes, rusage.max_ride_bytes) +
        ",\"quota_alert\":" + (rusage.quota_alert ? "true" : "false") +
        ",\"leaderboards\":" + larecomp::online::JsonString(boards.Summary()) +
        ",\"lb_views\":" + std::to_string(lusage.views) +
        ",\"lb_rows\":" + std::to_string(lusage.rows) +
        ",\"lb_bytes\":" + std::to_string(lusage.bytes) +
        ",\"lb_max_views\":" + std::to_string(lusage.max_views) +
        ",\"lb_max_rows\":" + std::to_string(lusage.max_rows) +
        ",\"lb_max_bytes\":" + std::to_string(lusage.max_bytes) +
        ",\"lb_views_percent\":" + PercentText(lusage.views, lusage.max_views) +
        ",\"lb_rows_percent\":" + PercentText(lusage.rows, lusage.max_rows) +
        ",\"lb_bytes_percent\":" + PercentText(lusage.bytes, lusage.max_bytes) +
        ",\"lb_quota_alert\":" + (lusage.quota_alert ? "true" : "false") +
        ",\"decals\":" + larecomp::online::JsonString(decals ? decals->Summary() : "") +
        ",\"abuse\":{\"limiter\":" + abuse.limiter.StatusJson() +
        ",\"bans\":" + abuse.bans.StatusJson() +
        ",\"counters\":" + abuse.counters.Json() + "}}\n";
    resp.body.assign(json.begin(), json.end());
    return;
  }
  const std::string peer = larecomp::online::PeerAddressKey(req.peer);
  namespace ab = larecomp::online::abuse;
  const std::shared_ptr<const ab::BanSnapshot> snapshot = abuse.bans.snapshot();
  const int64_t now_unix = abuse.bans.NowUnixSeconds();
  uint32_t peer_ip = 0;
  const bool has_ip = ab::ParseIpv4Host(peer, &peer_ip);
  auto banned_address = [&] { return has_ip && snapshot->IsBannedAddress(peer_ip, now_unix); };
  auto refusal_log = [&](const std::string& action, const ab::BucketClass cls) {
    const std::string cls_name = ab::BucketClassName(cls);
    uint64_t count = 1;
    if (abuse.log.Allow(action + ":" + cls_name, &count)) {
      Log(ab::SummaryLine(action, "rmr", cls_name, req.peer, count));
    }
  };
  auto send_lb_error = [&](uint32_t err) {
    lb::Response out;
    out.err = err;
    resp.status = 200;
    resp.content_type = "application/octet-stream";
    resp.body = lb::EncodeResponse(out);
  };
  auto send_rmr_error = [&](uint32_t err) {
    rmr::Response out;
    out.err = err;
    resp.status = 200;
    resp.content_type = "application/octet-stream";
    resp.body = rmr::EncodeResponse(out);
  };
  auto plain_forbidden = [&] {
    resp.status = 403;
    resp.content_type = "text/plain; charset=utf-8";
    const std::string text = "forbidden\n";
    resp.body.assign(text.begin(), text.end());
  };
  // A GET reads the summary line: it takes the same per-address and per-network
  // buckets a control request does, so a client cannot poll it in a loop.
  auto get_rate_refused = [&] {
    if (!has_ip) return false;
    const ab::ConsumeResult rate =
        abuse.limiter.Consume({{ab::BucketScope::kAddress, ab::Ipv4AddressKey(peer_ip)},
                               {ab::BucketScope::kNetwork, ab::Ipv4Net24Key(peer_ip)}},
                              ab::BucketClass::kControl);
    if (rate.allowed) return false;
    abuse.counters.Add("rate_refused");
    abuse.counters.Add("rate_refused_get");
    refusal_log("rate", ab::BucketClass::kControl);
    resp.status = 429;
    resp.content_type = "text/plain; charset=utf-8";
    const std::string text = "too many requests\n";
    resp.body.assign(text.begin(), text.end());
    return true;
  };
  if (path == lb::kHttpPath) {
    if (req.method == "GET") {
      if (banned_address()) {
        abuse.counters.Add("banned_address");
        plain_forbidden();
        return;
      }
      if (get_rate_refused()) return;
      const std::string text = "Leaderboards: " + boards.Summary() + "\n";
      resp.content_type = "text/plain; charset=utf-8";
      resp.body.assign(text.begin(), text.end());
      return;
    }
    if (req.method != "POST") {
      resp.status = 405;
      return;
    }
    if (banned_address()) {
      abuse.counters.Add("banned_address");
      refusal_log("ban", ab::BucketClass::kControl);
      send_lb_error(lb::kNotAllowed);
      return;
    }
    lb::Request lreq;
    const bool decoded = lb::DecodeRequest(req.body, lreq);
    uint64_t owner = 0;
    std::string key;
    if (decoded) {
      owner = rmr::OwnerKeyFromToken(lreq.token);
      key = rmr::TokenKeyHex(lreq.token);
      if (snapshot->IsBannedOwner(owner, now_unix)) {
        abuse.counters.Add("banned_owner");
        refusal_log("ban", ab::BucketClass::kControl);
        send_lb_error(lb::kNotAllowed);
        return;
      }
      if (snapshot->IsBannedKey(key, now_unix)) {
        abuse.counters.Add("banned_key");
        refusal_log("ban", ab::BucketClass::kControl);
        send_lb_error(lb::kNotAllowed);
        return;
      }
    }
    const ab::BucketClass cls = decoded
        ? (lreq.op == lb::Op::kWrite ? ab::BucketClass::kLeaderboardWrite
                                     : ab::BucketClass::kRead)
        : ab::BucketClass::kControl;
    ab::ConsumeResult rate;
    if (decoded) {
      rate = has_ip
          ? abuse.limiter.Consume({{ab::BucketScope::kAddress, ab::Ipv4AddressKey(peer_ip)},
                                   {ab::BucketScope::kNetwork, ab::Ipv4Net24Key(peer_ip)},
                                   {ab::BucketScope::kOwner, owner}}, cls)
          : abuse.limiter.Consume({{ab::BucketScope::kOwner, owner}}, cls);
    } else if (has_ip) {
      rate = abuse.limiter.Consume({{ab::BucketScope::kAddress, ab::Ipv4AddressKey(peer_ip)},
                                    {ab::BucketScope::kNetwork, ab::Ipv4Net24Key(peer_ip)}},
                                   ab::BucketClass::kControl);
    }
    if (!rate.allowed) {
      abuse.counters.Add("rate_refused");
      abuse.counters.Add(std::string("rate_refused_") + ab::BucketClassName(cls));
      refusal_log("rate", cls);
      send_lb_error(lb::kNotAllowed);
      return;
    }
    std::string line;
    lb::Response lb_out;
    if (decoded) {
      lb_out = boards.Handle(lreq, &line, peer);
    } else {
      lb_out.err = lb::kInvalidArgs;
      line = "malformed request (" + std::to_string(req.body.size()) + " bytes)";
    }
    resp.body = lb::EncodeResponse(lb_out);
    Log(larecomp::online::LogAddress(req.peer, log_full_addresses) + "  lb " + line);
    return;
  }
  if (decals && path == larecomp::decals::net::kHttpPath) {
    namespace dn = larecomp::decals::net;
    if (req.method != "POST") {
      resp.status = 405;
      return;
    }
    dn::Request q;
    const bool decoded = dn::Decode(req.body, q);
    dn::Reply reply;
    std::string line = "malformed request (" + std::to_string(req.body.size()) + " bytes)";
    const uint64_t owner = decoded ? rmr::OwnerKeyFromToken(q.token) : 0;
    ab::BucketClass cls = ab::BucketClass::kControl;
    if (decoded) {
      switch (q.op) {
        case dn::Op::kPublish: cls = ab::BucketClass::kWrite; break;
        case dn::Op::kPut: cls = ab::BucketClass::kUpload; break;
        case dn::Op::kSheet: cls = ab::BucketClass::kRead; break;
        case dn::Op::kGet: cls = ab::BucketClass::kDownload; break;
        case dn::Op::kReport: break;
        case dn::Op::kBlocked: cls = ab::BucketClass::kRead; break;
      }
    }
    const bool banned = banned_address() ||
        (decoded && (snapshot->IsBannedOwner(owner, now_unix) ||
                     snapshot->IsBannedKey(rmr::TokenKeyHex(q.token), now_unix)));
    ab::ConsumeResult rate;
    if (banned) {
      abuse.counters.Add("banned_decals");
      refusal_log("ban", cls);
      reply.status = dn::Status::kRefused;
    } else {
      if (decoded) {
        rate = has_ip
            ? abuse.limiter.Consume({{ab::BucketScope::kAddress, ab::Ipv4AddressKey(peer_ip)},
                                     {ab::BucketScope::kNetwork, ab::Ipv4Net24Key(peer_ip)},
                                     {ab::BucketScope::kOwner, owner}}, cls)
            : abuse.limiter.Consume({{ab::BucketScope::kOwner, owner}}, cls);
      } else if (has_ip) {
        rate = abuse.limiter.Consume({{ab::BucketScope::kAddress, ab::Ipv4AddressKey(peer_ip)},
                                      {ab::BucketScope::kNetwork, ab::Ipv4Net24Key(peer_ip)}}, cls);
      }
      if (!rate.allowed) {
        abuse.counters.Add("rate_refused");
        abuse.counters.Add(std::string("rate_refused_") + ab::BucketClassName(cls));
        refusal_log("rate", cls);
        reply.status = dn::Status::kBusy;
      } else if (decoded) {
        reply = decals->Handle(q, owner, peer, &line);
      }
    }
    resp.content_type = "application/octet-stream";
    resp.body = dn::Encode(q.op, reply);
    if (!banned && rate.allowed)
      Log(larecomp::online::LogAddress(req.peer, log_full_addresses) + "  decals " + line);
    return;
  }
  if (path != rmr::kHttpPath) {
    resp.status = 404;
    return;
  }
  if (req.method == "GET") {
    if (banned_address()) {
      abuse.counters.Add("banned_address");
      plain_forbidden();
      return;
    }
    if (get_rate_refused()) return;
    const std::string text = "Rate My Ride server: " + store.Summary() + "\n";
    resp.content_type = "text/plain; charset=utf-8";
    resp.body.assign(text.begin(), text.end());
    return;
  }
  if (req.method != "POST") {
    resp.status = 405;
    return;
  }
  if (banned_address()) {
    abuse.counters.Add("banned_address");
    refusal_log("ban", ab::BucketClass::kControl);
    send_rmr_error(rmr::kNotAllowed);
    return;
  }
  rmr::Request rreq;
  const bool decoded = rmr::DecodeRequest(req.body, rreq);
  uint64_t owner = 0;
  std::string key;
  if (decoded) {
    owner = rmr::OwnerKeyFromToken(rreq.token);
    key = rmr::TokenKeyHex(rreq.token);
    if (snapshot->IsBannedOwner(owner, now_unix)) {
      abuse.counters.Add("banned_owner");
      refusal_log("ban", ab::BucketClass::kControl);
      send_rmr_error(rmr::kNotAllowed);
      return;
    }
    if (snapshot->IsBannedKey(key, now_unix)) {
      abuse.counters.Add("banned_key");
      refusal_log("ban", ab::BucketClass::kControl);
      send_rmr_error(rmr::kNotAllowed);
      return;
    }
  }
  const ab::BucketClass cls = decoded ? RmrClassForOp(rreq.op) : ab::BucketClass::kControl;
  ab::ConsumeResult rate;
  if (decoded) {
    rate = has_ip
        ? abuse.limiter.Consume({{ab::BucketScope::kAddress, ab::Ipv4AddressKey(peer_ip)},
                                 {ab::BucketScope::kNetwork, ab::Ipv4Net24Key(peer_ip)},
                                 {ab::BucketScope::kOwner, owner}}, cls)
        : abuse.limiter.Consume({{ab::BucketScope::kOwner, owner}}, cls);
  } else if (has_ip) {
    rate = abuse.limiter.Consume({{ab::BucketScope::kAddress, ab::Ipv4AddressKey(peer_ip)},
                                  {ab::BucketScope::kNetwork, ab::Ipv4Net24Key(peer_ip)}},
                                 ab::BucketClass::kControl);
  }
  if (!rate.allowed) {
    abuse.counters.Add("rate_refused");
    abuse.counters.Add(std::string("rate_refused_") + ab::BucketClassName(cls));
    refusal_log("rate", cls);
    send_rmr_error(rmr::kNotAllowed);
    return;
  }
  std::string line;
  rmr::Response rmr_out;
  if (decoded) {
    rmr::Store::BanSets ban_sets;
    ban_sets.ride_bans = &snapshot->ride_bans();
    ban_sets.owner_bans = &snapshot->owner_bans();
    rmr_out = store.Handle(rreq, &line, peer, ban_sets, now_unix);
  } else {
    rmr_out.err = rmr::kInvalidArgs;
    line = "malformed request (" + std::to_string(req.body.size()) + " bytes)";
  }
  resp.body = rmr::EncodeResponse(rmr_out);
  Log(larecomp::online::LogAddress(req.peer, log_full_addresses) + "  " + line);
}

}  // namespace

int main(int argc, char** argv) {
  larecomp::online::LogWriterScope log_writer;
  uint16_t port = rmr::kDefaultPort;
  const char* bind_option = nullptr;
  bool log_full_addresses = false;
  size_t http_per_ip = 4;
  size_t http_body_budget = rmr::net::kServerBodyBudgetBytes;
  rmr::Store::Limits rmr_limits;
  lb::Store::Limits lb_limits;
  larecomp::decals::net::Store::Limits decal_limits;
  larecomp::online::abuse::LimiterOptions limiter_options = DefaultRmrAbuseOptions();
  std::string bans_file;
  std::filesystem::path data = ExeDir(argv[0]) / "rmr_data";
  std::filesystem::path admin_key_path;
  std::filesystem::path admin_audit_log;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto flag_value = [&](const char* name) -> const char* {
      if (arg == name) return i + 1 < argc ? argv[++i] : nullptr;
      const std::string prefix = std::string(name) + "=";
      if (arg.rfind(prefix, 0) == 0) return arg.c_str() + prefix.size();
      return nullptr;
    };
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
    } else if (const char* v = flag_value("--max-rides")) {
      if (!ParseU64(v, &rmr_limits.max_rides)) {
        std::fprintf(stderr, "invalid --max-rides\n");
        return 2;
      }
    } else if (const char* v = flag_value("--max-ride-bytes")) {
      if (!ParseU64(v, &rmr_limits.max_ride_bytes)) {
        std::fprintf(stderr, "invalid --max-ride-bytes\n");
        return 2;
      }
    } else if (const char* v = flag_value("--new-rides-per-address-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --new-rides-per-address-per-day\n");
        return 2;
      }
      rmr_limits.new_rides_per_address_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--writes-per-address-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --writes-per-address-per-day\n");
        return 2;
      }
      rmr_limits.writes_per_address_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--ratings-per-address-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --ratings-per-address-per-day\n");
        return 2;
      }
      rmr_limits.ratings_per_address_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--new-rides-per-owner-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --new-rides-per-owner-per-day\n");
        return 2;
      }
      rmr_limits.new_rides_per_owner_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--writes-per-owner-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --writes-per-owner-per-day\n");
        return 2;
      }
      rmr_limits.writes_per_owner_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--ratings-per-owner-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --ratings-per-owner-per-day\n");
        return 2;
      }
      rmr_limits.ratings_per_owner_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--new-lb-rows-per-owner-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --new-lb-rows-per-owner-per-day\n");
        return 2;
      }
      lb_limits.new_rows_per_owner_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--quota-alert-percent")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n < 1 || n > 100) {
        std::fprintf(stderr, "invalid --quota-alert-percent\n");
        return 2;
      }
      rmr_limits.quota_alert_percent = static_cast<uint32_t>(n);
      lb_limits.quota_alert_percent = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--max-decal-bytes")) {
      if (!ParseU64(v, &decal_limits.max_bytes)) {
        std::fprintf(stderr, "invalid --max-decal-bytes\n");
        return 2;
      }
    } else if (const char* v = flag_value("--decals-per-owner-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --decals-per-owner-per-day\n");
        return 2;
      }
      decal_limits.pictures_per_owner_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--decals-per-address-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --decals-per-address-per-day\n");
        return 2;
      }
      decal_limits.pictures_per_address_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--max-lb-views")) {
      if (!ParseU64(v, &lb_limits.max_views)) {
        std::fprintf(stderr, "invalid --max-lb-views\n");
        return 2;
      }
    } else if (const char* v = flag_value("--max-lb-rows")) {
      if (!ParseU64(v, &lb_limits.max_rows)) {
        std::fprintf(stderr, "invalid --max-lb-rows\n");
        return 2;
      }
    } else if (const char* v = flag_value("--max-lb-bytes")) {
      if (!ParseU64(v, &lb_limits.max_bytes)) {
        std::fprintf(stderr, "invalid --max-lb-bytes\n");
        return 2;
      }
    } else if (const char* v = flag_value("--new-lb-rows-per-address-per-day")) {
      uint64_t n = 0;
      if (!ParseU64(v, &n) || n > 1000000) {
        std::fprintf(stderr, "invalid --new-lb-rows-per-address-per-day\n");
        return 2;
      }
      lb_limits.new_rows_per_address_day = static_cast<uint32_t>(n);
    } else if (const char* v = flag_value("--admin-key-file")) {
      if (!v || !*v) {
        std::fprintf(stderr, "invalid --admin-key-file\n");
        return 2;
      }
      admin_key_path = v;
    } else if (const char* v = flag_value("--admin-audit-log")) {
      if (!v || !*v) {
        std::fprintf(stderr, "invalid --admin-audit-log\n");
        return 2;
      }
      admin_audit_log = v;
    } else if (const char* v = flag_value("--bans-file")) {
      if (!v || !*v) {
        std::fprintf(stderr, "invalid --bans-file\n");
        return 2;
      }
      bans_file = v;
    } else if (arg.rfind("--rate-", 0) == 0) {
      std::string spec = arg.substr(7);
      std::string value;
      const size_t eq = spec.find('=');
      if (eq != std::string::npos) {
        value = spec.substr(eq + 1);
        spec.resize(eq);
      } else if (i + 1 < argc) {
        value = argv[++i];
      }
      bool per_sec = false, burst = false;
      if (spec.size() > 8 && spec.compare(spec.size() - 8, 8, "-per-sec") == 0) {
        spec.resize(spec.size() - 8);
        per_sec = true;
      } else if (spec.size() > 6 && spec.compare(spec.size() - 6, 6, "-burst") == 0) {
        spec.resize(spec.size() - 6);
        burst = true;
      }
      larecomp::online::abuse::BucketClass cls = larecomp::online::abuse::BucketClass::kRead;
      double number = 0.0;
      if ((!per_sec && !burst) || !BucketClassByName(spec, &cls) ||
          !ParseNonNegDouble(value.c_str(), &number)) {
        std::fprintf(stderr, "invalid %s\n", arg.c_str());
        return 2;
      }
      auto& policy = limiter_options.policies[static_cast<size_t>(cls)];
      if (per_sec) policy.rate_per_sec = number;
      else policy.burst = number;
    } else if (arg == "--help" || arg == "-h") {
      std::printf("usage: %s [--port %u] [--bind <ip>] [--data-dir <dir>] [--http-per-ip 4] [--http-body-budget 67108864]\n"
                  "  [--max-rides 10000] [--max-ride-bytes 2147483648]\n"
                  "  [--new-rides-per-address-per-day 1000] [--writes-per-address-per-day 2500]\n"
                  "  [--ratings-per-address-per-day 25000]\n"
                  "  [--new-rides-per-owner-per-day 20] [--writes-per-owner-per-day 50]\n"
                  "  [--ratings-per-owner-per-day 500] [--new-lb-rows-per-owner-per-day 500]\n"
                  "  [--quota-alert-percent 85] [--max-lb-views 1024] [--max-lb-rows 200000] [--max-lb-bytes 67108864]\n"
                  "  [--new-lb-rows-per-address-per-day 25000] [--admin-key-file <path>]\n"
                  "  [--admin-audit-log <path>]\n"
                  "  [--max-decal-bytes 1073741824] [--decals-per-owner-per-day 60]\n"
                  "  [--decals-per-address-per-day 600]\n"
                  "  [--bans-file <path>]\n"
                  "  [--rate-<read|write|upload|download|rate|leaderboard_write|control>-per-sec <n>]\n"
                  "  [--rate-<class>-burst <n>]\n"
                  "  [--log-full-addresses]\n", argv[0], rmr::kDefaultPort);
      std::printf("--data <dir> is accepted as an alias of --data-dir.\n");
      std::printf("Client addresses are masked by default; --log-full-addresses enables full logging.\n");
      std::printf("--rate-<class>-per-sec 0 turns that class's limiter off (unlimited).\n");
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
  store.SetLimits(rmr_limits);
  if (!store.Open(&error)) {
    std::fprintf(stderr, "cannot open the ride database: %s\n", error.c_str());
    return 1;
  }
  lb::Store boards(data / "leaderboards");
  boards.SetLimits(lb_limits);
  if (!boards.Open(&error)) {
    std::fprintf(stderr, "cannot open the leaderboards: %s\n", error.c_str());
    return 1;
  }
  larecomp::decals::net::Store decals(data / "decals" / "decals.sqlite3");
  decals.SetLimits(decal_limits);
  if (!decals.Open(&error)) {
    std::fprintf(stderr, "cannot open the decals: %s\n", error.c_str());
    return 1;
  }
  store.AttachBoards(&boards);
  boards.AttachOwnerTokenCheck(
      [&store](uint64_t owner, const rmr::Token& token, bool legacy_row,
               std::string* log) {
        return store.CheckOwnerToken(owner, token, legacy_row, log);
      });
  boards.AttachOwnerTokenPin(
      [&store](uint64_t owner, const rmr::Token& token, bool legacy_row,
               std::string* log) {
        return store.PinOwnerToken(owner, token, legacy_row, log);
      });
  if (admin_key_path.empty()) admin_key_path = data / "rmr_admin.key";
  if (admin_audit_log.empty()) admin_audit_log = data / "rmr_admin_audit.log";
  if (!EnsureAdminAuditWritable(admin_audit_log)) {
    std::fprintf(stderr, "cannot create or open the admin audit log in %s\n",
                 admin_audit_log.string().c_str());
    return 2;
  }
  std::string admin_key;
  if (!larecomp::online::LoadOrCreateAdminKey(admin_key_path, admin_key)) {
    std::fprintf(stderr, "cannot securely load or create the admin key in %s\n",
                 admin_key_path.string().c_str());
    return 1;
  }
  AbuseRuntime abuse(limiter_options, bans_file, {}, {}, {},
                     [](const std::string& line) { Log(line); });
  abuse.bans.ReloadNow();
  const int64_t started = static_cast<int64_t>(std::time(nullptr));
  auto handler = [&](const rmr::net::HttpRequest& req, rmr::net::HttpResponse& resp) {
    HandleRmrHttp(req, resp, store, boards, log_full_addresses, started, admin_key, abuse,
                  admin_audit_log, &decals);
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
  Log(decals.Summary());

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
  const bool decals_saved = decals.SaveNow();
  if (!decals_saved) std::fprintf(stderr, "cannot save the decals on shutdown\n");
  const bool saved = store_saved && boards_saved && decals_saved;
  Log("stopped (" + store.Summary() + "; " + boards.Summary() + ")");
  return saved ? 0 : 1;
}

//
// larecomp_master_server: the list of relays the in-game server browser shows.
//
// Relays with `master = "<this host>:31003"` in their server.toml announce
// themselves here every 30 s over UDP. The master never lists an address on
// the relay's word: it sends a details query to the announced address and
// lists it only when the answer carries a proof made with the secret from the
// announce (browser::ListingProof), so
// a listed relay is one players can actually reach. A relay that stops
// answering drops off after ~100 s.
//
//   larecomp_master_server [--port 31003] [--bind <ip>]
//
// It listens on every interface unless --bind <ip> (or LARECOMP_BIND in the
// environment) names one local IPv4 address, for UDP and TCP alike:
// --bind 127.0.0.1 keeps it on this machine (the local test trio; nothing
// reaches it from the network, Windows Firewall stays quiet). A master bound
// to one address sends its probes from that address, so it only lists relays
// that address can reach (on 127.0.0.1: relays on this machine).
//
// UDP <port>  announces in, details probes out (../protocol/browser_protocol.h)
// TCP <port>  HTTP:
//   GET  /servers  -> text/plain, one "host:port" per line (what the game reads)
//   POST /servers  -> the same (the game's HTTP helper only POSTs)
//   GET  /         -> plain-text status: every listed relay with its name
//   POST /identity/v1         -> nick registry (identity_registry.h)
//   GET  /identity/v1/pubkey  -> the key relays pin as identity_master_key
//
//   --transfer-hold-hours N  how long a recovery code waits before the nick
//                            moves, while the owner can cancel (default 168)
//   --expire-days N          a nick unused this long is free again (default 90)
//   --registrations-per-ip-per-day N  new nicks per caller IP per day (default 50)
//   --registrations-per-day N         global new-nick cap per day (default 0 = no cap)
//   --requests-per-ip-per-minute N    registry requests per caller IP (default 120)
//   --recover-per-ip-per-hour N       recovery attempts per caller IP (default 20)
//   --recover-per-nick-per-hour N     recovery attempts per nick (default 5)
//   --accept-announce-from <ip>       ignore UDP announces whose source IP is not this address
//   --http-body-budget N              global buffered request-body budget (default 67108864)
//   --admin-port N                    admin panel on 127.0.0.1:N only (default off); the key is in
//                                     master_admin.key in the data directory
//   --reserved-names <file>           reserved nicks, one per line, each with an optional tab and
//                                     key fingerprint (default master_reserved_names.txt in the
//                                     data directory; read at start)
//
// Open UDP and TCP <port> inbound on the host's firewall.
//

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "../bind_address.h"
#include "../log_address.h"
#include "../log_writer.h"
#include "../rate_my_ride/rmr_net.h"
#include "../socket_safety.h"
#include "../protocol/browser_protocol.h"
#include "../server_status.h"
#include "../server_version.h"
#include "identity_registry.h"
#include "master_admin.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
#define MASTER_CLOSESOCK closesocket
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
#define INVALID_SOCKET (-1)
#define MASTER_CLOSESOCK ::close
#endif

#include "../socket_activation.h"

namespace br = larecomp::browser;

namespace {

// Limits that keep one announcer from filling the list or using the master to
// send probes at someone else.
constexpr size_t kMaxListed = 1024;
constexpr int kMaxListedPerSourceIp = 16;
constexpr int kAnnouncesPerSourceIpPerMinute = 40;
// A relay that is already listed and announces again with the secret it was
// listed with is not charged to the per-source budget above (a spoofed source
// cannot know the secret); it has its own, larger one.
constexpr int kRefreshesPerSourceIpPerMinute = 120;
constexpr int64_t kProbeTimeoutMs = 3000;
constexpr size_t kMaxPendingProbes = 4096;
// Probes in flight to one destination address: the master never lets one
// victim (or one relay) own the table.
constexpr int kMaxPendingPerDestination = 16;
constexpr size_t kPendingReserve = 1024;
// Host names are looked up on a small pool, off the UDP thread. One lookup per
// announcing source at a time, a bounded queue per source, and an entry that
// waited longer than the age below is dropped: its relay announces again in
// kAnnounceEverySec.
constexpr size_t kResolverThreads = 4;
constexpr size_t kMaxQueuedPerSource = 4;
constexpr int64_t kResolveQueueMaxAgeMs = 3000;
// How long the address a listed relay was probed at is reused instead of
// looking its host name up again.
constexpr int64_t kResolvedCacheMs = 300000;
constexpr size_t kMaxIdentityRequestBytes = rmr::net::kMasterIdentityBodyBytes;

std::atomic<bool> g_stop{false};
bool g_log_full_addresses = false;
uint32_t g_accept_announce_from = 0;  // host order; 0 = accept from any address

void OnSignal(int) { g_stop.store(true); }

void Log(const std::string& msg) {
  char stamp[32]{};
  const std::time_t t = std::time(nullptr);
  std::tm local{};
#if defined(_WIN32)
  const bool have_time = localtime_s(&local, &t) == 0;
#else
  const bool have_time = localtime_r(&t, &local) != nullptr;
#endif
  if (have_time) std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
  larecomp::online::WriteLog("[" + std::string(stamp) + "] " + msg + "\n");
}

int64_t NowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string IpStr(uint32_t net_ip) {
  char b[64];
  in_addr a;
  a.s_addr = net_ip;
  inet_ntop(AF_INET, &a, b, sizeof(b));
  return b;
}

// Announced host names are public server names; numeric addresses are masked.
std::string LogRelayAddress(const std::string& address) {
  const std::string masked = larecomp::online::LogAddress(address, g_log_full_addresses);
  return masked == "[address hidden]" ? address : masked;
}

// A host name or IPv4 as announced: letters, digits, dots and dashes only.
bool CleanHost(const char (&raw)[64], std::string& out) {
  out.clear();
  for (char c : raw) {
    if (c == 0) break;
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '.' || c == '-';
    if (!ok) return false;
    out += c;
  }
  return true;
}

bool ParseLimit(const char* text, int* out, bool allow_zero = false) {
  if (!text || !*text) return false;
  char* end = nullptr;
  errno = 0;
  const long value = std::strtol(text, &end, 10);
  if (errno != 0 || !end || *end != '\0' || value < (allow_zero ? 0 : 1) || value > 1000000)
    return false;
  *out = static_cast<int>(value);
  return true;
}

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

// Printable text from a relay, for the status page and the log only.
template <size_t N>
std::string Printable(const char (&raw)[N]) {
  std::string out;
  for (size_t i = 0; i < N && raw[i]; ++i) {
    const unsigned char c = static_cast<unsigned char>(raw[i]);
    out += (c >= 0x20 && c != 0x7F) ? static_cast<char>(c) : '?';
  }
  return out;
}

struct Listing {
  std::string host;  // as players connect to it
  uint16_t port = 0;
  uint32_t announcer_ip = 0;  // network order
  std::string secret;         // the announcing relay run's, 16 bytes
  std::string name;
  int players = 0;
  int rooms = 0;
  int64_t verified_ms = 0;
  sockaddr_in resolved{};   // where the verified probe went
  int64_t resolved_ms = 0;  // when that address was looked up
};

struct Probe {
  std::string key;  // "host:port"
  std::string host;
  uint16_t port = 0;
  uint32_t announcer_ip = 0;
  std::string secret;  // 16 bytes
  sockaddr_in resolved{};
  int64_t deadline_ms = 0;
  int64_t queued_ms = 0;    // when the announce waited for a lookup
  int64_t resolved_ms = 0;  // when `resolved` was looked up
  bool trusted = false;     // a listed relay announcing with its own secret
};

std::mutex g_mtx;
std::map<std::string, Listing> g_listed;           // key "host:port"
std::unordered_map<uint32_t, Probe> g_pending;     // token -> probe sent
std::deque<Probe> g_to_resolve;                    // announces waiting for a DNS lookup
std::unordered_map<uint32_t, int> g_pending_by_dest;  // destination address -> probes in flight
std::unordered_set<uint32_t> g_resolving;          // announcing sources with a lookup running
std::condition_variable g_resolve_cv;
socket_t g_sock = INVALID_SOCKET;

void ErasePendingLocked(std::unordered_map<uint32_t, Probe>::iterator it) {
  auto dest = g_pending_by_dest.find(it->second.resolved.sin_addr.s_addr);
  if (dest != g_pending_by_dest.end() && --dest->second <= 0) g_pending_by_dest.erase(dest);
  g_pending.erase(it);
}

// Registers the probe and sends it. False (nothing sent) when the table or the
// destination's share of it is full. The caller holds g_mtx.
// A trusted probe (a listed relay announcing again with its secret) is not held
// to the per-destination share and may use a reserve above the table size, so a
// flood of unauthenticated announces naming the relay's address cannot keep it
// from being probed.
bool StartProbeLocked(Probe& p, std::mt19937& rng, int64_t now) {
  if (g_pending.size() >= kMaxPendingProbes + (p.trusted ? kPendingReserve : 0)) return false;
  int& at_dest = g_pending_by_dest[p.resolved.sin_addr.s_addr];
  if (!p.trusted && at_dest >= kMaxPendingPerDestination) {
    if (at_dest <= 0) g_pending_by_dest.erase(p.resolved.sin_addr.s_addr);
    return false;
  }
  br::DetailsMsg q{};
  q.hdr.magic = br::kMagic;
  q.hdr.version = br::kVersion;
  q.hdr.type = br::kDetailsQuery;
  do {
    q.token = rng();
  } while (g_pending.count(q.token));
  p.deadline_ms = now + kProbeTimeoutMs;
  ++at_dest;
  g_pending[q.token] = p;
  sendto(g_sock, reinterpret_cast<const char*>(&q), sizeof(q), larecomp::online::SendFlags(),
         reinterpret_cast<const sockaddr*>(&p.resolved), sizeof(p.resolved));
  return true;
}

void Expire(int64_t now) {
  for (auto it = g_listed.begin(); it != g_listed.end();) {
    if (now - it->second.verified_ms > int64_t(br::kListingTtlSec) * 1000) {
      Log("unlisted " + LogRelayAddress(it->first) + " \"" + it->second.name + "\" (stopped answering)");
      it = g_listed.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = g_pending.begin(); it != g_pending.end();) {
    if (now > it->second.deadline_ms) {
      larecomp::master_admin::C().probe_timeouts.fetch_add(1, std::memory_order_relaxed);
      auto next = std::next(it);
      ErasePendingLocked(it);
      it = next;
    } else {
      ++it;
    }
  }
}

// Host-name lookup. A host test replaces it to model a name server that does
// not answer.
std::function<int(const char*, const char*, const addrinfo*, addrinfo**)> g_lookup;

int Lookup(const char* host, const char* service, const addrinfo* hints, addrinfo** res) {
  return g_lookup ? g_lookup(host, service, hints, res) : getaddrinfo(host, service, hints, res);
}

// Resolves announced host names off the UDP thread (a lookup can take
// seconds) and sends the details probe.
void ResolveLoop() {
  std::mt19937 rng{std::random_device{}()};
  for (;;) {
    Probe p;
    int64_t started;
    {
      std::unique_lock<std::mutex> lk(g_mtx);
      auto ready = [] {
        return std::find_if(g_to_resolve.begin(), g_to_resolve.end(),
                            [](const Probe& q) { return !g_resolving.count(q.announcer_ip); });
      };
      if (!g_resolve_cv.wait_for(lk, std::chrono::seconds(1),
                                 [&] { return g_stop.load() || ready() != g_to_resolve.end(); }))
        continue;
      if (g_stop.load()) return;
      auto it = ready();
      p = std::move(*it);
      g_to_resolve.erase(it);
      started = NowMs();
      if (started - p.queued_ms > kResolveQueueMaxAgeMs) continue;
      g_resolving.insert(p.announcer_ip);
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    const std::string service = std::to_string(p.port);
    const bool found = Lookup(p.host.c_str(), service.c_str(), &hints, &res) == 0 && res;
    if (found) {
      std::memcpy(&p.resolved, res->ai_addr, sizeof(p.resolved));
      freeaddrinfo(res);
    }
    std::lock_guard<std::mutex> lk(g_mtx);
    // Only time eligible for a worker counts against the queue deadline.
    const int64_t finished = NowMs();
    for (Probe& waiting : g_to_resolve)
      if (waiting.announcer_ip == p.announcer_ip)
        waiting.queued_ms += finished - (std::max)(started, waiting.queued_ms);
    g_resolving.erase(p.announcer_ip);
    g_resolve_cv.notify_all();
    if (!found) continue;
    StartProbeLocked(p, rng, NowMs());
  }
}

void UdpLoop() {
  std::mt19937 rng{std::random_device{}()};
  std::unordered_map<uint32_t, std::pair<int64_t, int>> rate;  // ip -> {minute, count}
  std::unordered_map<uint32_t, std::pair<int64_t, int>> refresh_rate;
  uint8_t buf[2048];
  int64_t last_expire = NowMs();
  while (!g_stop.load()) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(g_sock, &set);
    timeval tv{0, 250000};
    const int sel = select(int(g_sock) + 1, &set, nullptr, nullptr, &tv);
    const int64_t now = NowMs();
    if (now - last_expire >= 1000) {
      last_expire = now;
      std::lock_guard<std::mutex> lk(g_mtx);
      Expire(now);
    }
    if (sel <= 0) continue;

    sockaddr_in src{};
    socklen_t len = sizeof(src);
    const int n = recvfrom(g_sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                           reinterpret_cast<sockaddr*>(&src), &len);
    if (n < int(sizeof(br::Header))) continue;
    const auto* hdr = reinterpret_cast<const br::Header*>(buf);
    if (hdr->magic != br::kMagic || hdr->version != br::kVersion) continue;

    if (hdr->type == br::kAnnounce && n == int(sizeof(br::AnnounceMsg))) {
      const auto* m = reinterpret_cast<const br::AnnounceMsg*>(buf);
      const uint32_t ip = src.sin_addr.s_addr;
      larecomp::master_admin::C().announces_received.fetch_add(1, std::memory_order_relaxed);
      if (g_accept_announce_from != 0 && ip != htonl(g_accept_announce_from))
        larecomp::master_admin::C().refused_allowlist.fetch_add(1, std::memory_order_relaxed);
      if (g_accept_announce_from != 0 && ip != htonl(g_accept_announce_from)) continue;
      Probe p;
      if (!CleanHost(m->public_host, p.host) || m->public_port == 0) {
        larecomp::master_admin::C().refused_malformed.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (p.host.empty()) p.host = IpStr(ip);
      p.port = m->public_port;
      p.key = p.host + ":" + std::to_string(p.port);
      p.announcer_ip = ip;
      p.secret.assign(reinterpret_cast<const char*>(m->secret), sizeof(m->secret));

      std::lock_guard<std::mutex> lk(g_mtx);
      auto it = g_listed.find(p.key);
      const bool refresh = it != g_listed.end() && it->second.announcer_ip == ip &&
                           it->second.secret == p.secret;
      {
        auto& r = refresh ? refresh_rate[ip] : rate[ip];
        if (r.first != now / 60000) r = {now / 60000, 0};
        const int limit = refresh ? kRefreshesPerSourceIpPerMinute : kAnnouncesPerSourceIpPerMinute;
        if (++r.second > limit) {
          larecomp::master_admin::C().refused_rate.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        if (rate.size() > 65536) rate.clear();
        if (refresh_rate.size() > 65536) refresh_rate.clear();
      }
      if (it == g_listed.end()) {
        if (g_listed.size() >= kMaxListed) {
          larecomp::master_admin::C().refused_list_full.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        int from_ip = 0;
        for (const auto& kv : g_listed)
          if (kv.second.announcer_ip == ip) ++from_ip;
        if (from_ip >= kMaxListedPerSourceIp) {
          larecomp::master_admin::C().refused_source_cap.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
      }
      // A listed relay announcing again is probed at the address it was probed at,
      // and a numeric address needs no lookup: neither waits behind a host name.
      p.trusted = refresh;
      if (refresh && it->second.resolved_ms && now - it->second.resolved_ms < kResolvedCacheMs) {
        p.resolved = it->second.resolved;
        p.resolved_ms = it->second.resolved_ms;
        StartProbeLocked(p, rng, now);
        continue;
      }
      in_addr numeric{};
      if (inet_pton(AF_INET, p.host.c_str(), &numeric) == 1) {
        p.resolved.sin_family = AF_INET;
        p.resolved.sin_port = htons(p.port);
        p.resolved.sin_addr = numeric;
        p.resolved_ms = now;
        StartProbeLocked(p, rng, now);
        continue;
      }
      size_t queued_from_source = 0;
      for (const Probe& waiting : g_to_resolve)
        if (waiting.announcer_ip == ip) ++queued_from_source;
      if (queued_from_source < kMaxQueuedPerSource && g_to_resolve.size() < kMaxPendingProbes) {
        p.queued_ms = now;
        p.resolved_ms = now;
        g_to_resolve.push_back(std::move(p));
        g_resolve_cv.notify_one();
      }
    } else if (hdr->type == br::kDetails && n == int(sizeof(br::DetailsMsg))) {
      const auto* a = reinterpret_cast<const br::DetailsMsg*>(buf);
      std::lock_guard<std::mutex> lk(g_mtx);
      auto it = g_pending.find(a->token);
      if (it == g_pending.end()) {
        larecomp::master_admin::C().details_unmatched.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      const Probe p = it->second;
      // The answer must come from where the probe went, and from the relay
      // run that announced.
      if (src.sin_addr.s_addr != p.resolved.sin_addr.s_addr || src.sin_port != p.resolved.sin_port)
        continue;
      ErasePendingLocked(it);
      uint8_t secret[16];
      std::memcpy(secret, p.secret.data(), sizeof(secret));
      if (a->proof != br::ListingProof(secret, a->token)) {
        larecomp::master_admin::C().details_bad_proof.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      larecomp::master_admin::C().details_accepted.fetch_add(1, std::memory_order_relaxed);
      const bool fresh = !g_listed.count(p.key) || g_listed[p.key].secret != p.secret;
      Listing& l = g_listed[p.key];
      l.host = p.host;
      l.port = p.port;
      l.announcer_ip = p.announcer_ip;
      l.secret = p.secret;
      l.resolved = p.resolved;
      l.resolved_ms = p.resolved_ms;
      l.name = Printable(a->name);
      l.players = a->players;
      l.rooms = a->rooms;
      l.verified_ms = now;
      if (fresh) Log("listed " + LogRelayAddress(p.key) +
                     " \"" + l.name + "\" (announced from " +
                     larecomp::online::LogAddress(IpStr(p.announcer_ip), g_log_full_addresses) + ")");
    }
  }
}

// What the admin panel shows of the listing: copied under the lock, formatted by the
// caller without it.
void CopyListing(larecomp::master_admin::Snap& out) {
  std::lock_guard<std::mutex> lk(g_mtx);
  out.now_ms = NowMs();
  out.pending = g_pending.size();
  out.to_resolve = g_to_resolve.size();
  out.relays.reserve(g_listed.size());
  for (const auto& kv : g_listed) {
    larecomp::master_admin::Listed r;
    r.key = kv.first;
    r.name = kv.second.name;
    r.announcer = IpStr(kv.second.announcer_ip);
    r.players = kv.second.players;
    r.rooms = kv.second.rooms;
    r.verified_ms = kv.second.verified_ms;
    out.relays.push_back(std::move(r));
  }
}

void HandleMasterHttp(const rmr::net::HttpRequest& req, rmr::net::HttpResponse& res,
                      larecomp::identity::Registry& registry, const std::string& master_pub,
                      int64_t started) {
  larecomp::master_admin::C().http_requests.fetch_add(1, std::memory_order_relaxed);
  std::string path = req.path;
  if (const size_t q = path.find('?'); q != std::string::npos) path.resize(q);
  std::string body;
  res.content_type = "text/plain; charset=utf-8";
  if (path == "/status") {
    if (!larecomp::online::IsLoopbackPeer(req.peer)) {
      res.status = 404;
      body = "not found\n";
    } else if (req.method != "GET") {
      res.status = 405;
      body = "method not allowed\n";
    } else {
      size_t listed = 0;
      {
        std::lock_guard<std::mutex> lk(g_mtx);
        for (const auto& kv : g_listed)
          if (!larecomp::master_admin::Hidden().Has(kv.first)) ++listed;
      }
      const size_t nicks = registry.size();
      res.content_type = "application/json";
      body = "{\"service\":\"master\",\"version\":" +
             larecomp::online::JsonString(larecomp::online::kServerVersion) +
             ",\"started\":" + std::to_string(started) +
             ",\"pid\":" + std::to_string(larecomp::online::CurrentProcessId()) +
             ",\"servers\":" + std::to_string(listed) +
             ",\"nicks\":" + std::to_string(nicks) + "}\n";
    }
    res.body.assign(body.begin(), body.end());
    return;
  }
  if (path == larecomp::identity::kMasterPath && req.method == "POST") {
    const std::string peer_ip = req.peer.substr(0, req.peer.rfind(':'));
    body = registry.Handle(std::string(req.body.begin(), req.body.end()), peer_ip);
    res.body.assign(body.begin(), body.end());
    return;
  }
  if (path == larecomp::identity::kMasterKeyPath && req.method == "GET") {
    body = master_pub + "\n";
    res.body.assign(body.begin(), body.end());
    return;
  }
  std::lock_guard<std::mutex> lk(g_mtx);
  if (path == "/servers" && (req.method == "GET" || req.method == "POST")) {
    for (const auto& kv : g_listed)
      if (!larecomp::master_admin::Hidden().Has(kv.first)) body += kv.first + "\n";
  } else if (path == "/" && req.method == "GET") {
    size_t listed = 0;
    for (const auto& kv : g_listed) {
      if (larecomp::master_admin::Hidden().Has(kv.first)) continue;
      ++listed;
      body += kv.first + "  \"" + kv.second.name + "\"  players " +
              std::to_string(kv.second.players) + "  rooms " + std::to_string(kv.second.rooms) + "\n";
    }
    body = "larecomp master server: " + std::to_string(listed) + " relay(s) listed, " +
           std::to_string(registry.size()) + " nick(s) registered\nidentity_master_key = " +
           master_pub + "\n\n" + body;
  } else {
    res.status = 404;
    body = "not found\n";
  }
  res.body.assign(body.begin(), body.end());
}

}  // namespace

// The exe's folder, with a trailing slash: where the registry files live
// however the master is started.
std::string ExeDir(const char* argv0) {
  std::string exe;
#if defined(_WIN32)
  char path[MAX_PATH] = {};
  const DWORD len = GetModuleFileNameA(nullptr, path, MAX_PATH);
  if (len > 0 && len < MAX_PATH) exe.assign(path, len);
#endif
  if (exe.empty() && argv0) exe = argv0;
  const size_t slash = exe.find_last_of("\\/");
  return slash == std::string::npos ? std::string() : exe.substr(0, slash + 1);
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // registry lines show up as they happen
  larecomp::online::LogWriterScope log_writer;
  uint16_t port = br::kMasterPort;
  const char* bind_option = nullptr;
  const char* accept_announce_option = nullptr;
  size_t http_per_ip = 4;
  size_t http_body_budget = rmr::net::kServerBodyBudgetBytes;
  bool data_dir_given = false;
  int admin_port = -1;  // -1: the admin panel is off
  const char* reserved_names_option = nullptr;
  larecomp::identity::RegistryConfig id_config;
  id_config.dir = ExeDir(argc > 0 ? argv[0] : nullptr);
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--port" && i + 1 < argc) {
      const int p = std::atoi(argv[++i]);
      if (p > 0 && p < 65536) port = uint16_t(p);
    } else if (arg == "--bind" && i + 1 < argc) {
      bind_option = argv[++i];
    } else if (arg.rfind("--bind=", 0) == 0) {
      bind_option = argv[i] + 7;
    } else if (arg == "--accept-announce-from" && i + 1 < argc) {
      accept_announce_option = argv[++i];
    } else if (arg.rfind("--accept-announce-from=", 0) == 0) {
      accept_announce_option = argv[i] + 23;
    } else if (arg == "--data-dir" && i + 1 < argc) {
      id_config.dir = argv[++i];
      data_dir_given = true;
    } else if (arg.rfind("--data-dir=", 0) == 0) {
      id_config.dir = arg.substr(11);
      data_dir_given = true;
    } else if (arg == "--reserved-names" && i + 1 < argc) {
      reserved_names_option = argv[++i];
    } else if (arg.rfind("--reserved-names=", 0) == 0) {
      reserved_names_option = arg.c_str() + 17;
    } else if (arg == "--transfer-hold-hours" && i + 1 < argc) {
      id_config.transfer_hold_sec = int64_t(std::atof(argv[++i]) * 3600);
    } else if (arg == "--expire-days" && i + 1 < argc) {
      id_config.expire_sec = int64_t(std::atof(argv[++i]) * 86400);
    } else if (arg == "--requests-per-ip-per-minute" || arg.rfind("--requests-per-ip-per-minute=", 0) == 0) {
      const char* value = arg.find('=') != std::string::npos ? arg.c_str() + arg.find('=') + 1
                                                              : (i + 1 < argc ? argv[++i] : nullptr);
      if (!ParseLimit(value, &id_config.requests_per_ip_per_minute)) {
        Log("invalid --requests-per-ip-per-minute");
        return 2;
      }
    } else if (arg == "--recover-per-ip-per-hour" || arg.rfind("--recover-per-ip-per-hour=", 0) == 0) {
      const char* value = arg.find('=') != std::string::npos ? arg.c_str() + arg.find('=') + 1
                                                              : (i + 1 < argc ? argv[++i] : nullptr);
      if (!ParseLimit(value, &id_config.recover_per_ip_per_hour)) {
        Log("invalid --recover-per-ip-per-hour");
        return 2;
      }
    } else if (arg == "--recover-per-nick-per-hour" || arg.rfind("--recover-per-nick-per-hour=", 0) == 0) {
      const char* value = arg.find('=') != std::string::npos ? arg.c_str() + arg.find('=') + 1
                                                              : (i + 1 < argc ? argv[++i] : nullptr);
      if (!ParseLimit(value, &id_config.recover_per_nick_per_hour)) {
        Log("invalid --recover-per-nick-per-hour");
        return 2;
      }
    } else if (arg == "--registrations-per-ip-per-day" || arg.rfind("--registrations-per-ip-per-day=", 0) == 0) {
      const char* value = arg.find('=') != std::string::npos ? arg.c_str() + arg.find('=') + 1
                                                              : (i + 1 < argc ? argv[++i] : nullptr);
      if (!ParseLimit(value, &id_config.registrations_per_ip_per_day)) {
        Log("invalid --registrations-per-ip-per-day");
        return 2;
      }
    } else if (arg == "--registrations-per-day" || arg.rfind("--registrations-per-day=", 0) == 0) {
      const char* value = arg.find('=') != std::string::npos ? arg.c_str() + arg.find('=') + 1
                                                              : (i + 1 < argc ? argv[++i] : nullptr);
      if (!ParseLimit(value, &id_config.registrations_per_day, true)) {
        Log("invalid --registrations-per-day");
        return 2;
      }
    } else if (arg == "--transfer-hold-sec" && i + 1 < argc) {  // tests
      id_config.transfer_hold_sec = std::atoll(argv[++i]);
    } else if (arg == "--expire-sec" && i + 1 < argc) {  // tests
      id_config.expire_sec = std::atoll(argv[++i]);
    } else if (arg == "--admin-port" && i + 1 < argc) {
      char* end = nullptr;
      const long n = std::strtol(argv[++i], &end, 10);
      if (!*argv[i] || *end || n < 1 || n > 65535) {
        std::fprintf(stderr, "invalid admin port '%s' (use 1 to 65535)\n", argv[i]);
        return 2;
      }
      admin_port = static_cast<int>(n);
    } else if (arg == "--log-full-addresses") {
      g_log_full_addresses = true;
      id_config.log_full_addresses = true;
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
        Log("invalid --http-body-budget");
        return 2;
      }
    } else {
      std::printf("usage: larecomp_master_server [--port %u] [--bind <ip>] [--data-dir <dir>] [--transfer-hold-hours 168] "
                  "[--expire-days 90] [--http-per-ip 4] [--registrations-per-ip-per-day 50] "
                  "[--http-body-budget 67108864] "
                  "[--registrations-per-day 0] [--requests-per-ip-per-minute 120] "
                  "[--recover-per-ip-per-hour 20] [--recover-per-nick-per-hour 5] "
                  "[--accept-announce-from <ip>] [--admin-port <port>] [--reserved-names <file>] "
                  "[--log-full-addresses]\n",
                  unsigned(br::kMasterPort));
      std::printf("Client addresses are masked by default; --log-full-addresses enables full logging.\n");
      return (arg == "--help" || arg == "-h") ? 0 : 2;
    }
  }
  if (data_dir_given && id_config.dir.empty()) {
    Log("--data-dir needs a directory");
    return 2;
  }
  if (reserved_names_option && !*reserved_names_option) {
    Log("--reserved-names needs a file");
    return 2;
  }
  if (!id_config.dir.empty() && id_config.dir.back() != '/' && id_config.dir.back() != '\\')
    id_config.dir += '/';
  {
    std::error_code ec;
    if (!id_config.dir.empty()) std::filesystem::create_directories(id_config.dir, ec);
    if (ec) {
      Log("cannot create data directory " + id_config.dir + ": " + ec.message());
      return 1;
    }
  }
  {
    const std::string reserved_path = reserved_names_option
        ? std::string(reserved_names_option)
        : id_config.dir + "master_reserved_names.txt";
    std::error_code reserved_ec;
    const bool reserved_exists = std::filesystem::exists(reserved_path, reserved_ec);
    if (reserved_ec) {
      Log("reserved names: cannot inspect " + reserved_path + ": " + reserved_ec.message());
      return 1;
    }
    if (reserved_exists) {
      std::vector<larecomp::identity::ReservedName> reserved;
      std::string reserved_error;
      if (!larecomp::identity::ReadReservedNamesFile(reserved_path, &reserved, &reserved_error)) {
        Log("reserved names: " + reserved_path + ": " + reserved_error);
        return 1;
      }
      id_config.reserved_names = std::move(reserved);
      Log("reserved names: " + std::to_string(id_config.reserved_names.size()) + " in " + reserved_path);
    } else if (reserved_names_option) {
      Log("reserved names: cannot read " + reserved_path + " (file not found)");
      return 1;
    }
  }
  larecomp::online::BindAddress bind_to;
  {
    std::string error;
    if (!larecomp::online::ResolveBindAddress(bind_option, &bind_to, &error)) {
      Log(error);
      return 2;
    }
  }
  if (accept_announce_option) {
    uint32_t allowed = 0;
    if (!larecomp::online::ParseIpv4(accept_announce_option, &allowed) || allowed == 0) {
      Log("--accept-announce-from needs an IPv4 address");
      return 2;
    }
    g_accept_announce_from = allowed;
  }
  larecomp::identity::Registry registry;
  {
    std::string error;
    if (!registry.Open(id_config, &error)) {
      Log("nick registry: " + error);
      return 1;
    }
  }
  const std::string master_pub =
      larecomp::identity::ToHex(registry.public_key(), sizeof(registry.public_key()));
  const int64_t started = static_cast<int64_t>(std::time(nullptr));
  std::signal(SIGINT, OnSignal);
  std::signal(SIGTERM, OnSignal);

#if defined(_WIN32)
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    Log("WSAStartup failed");
    return 1;
  }
#endif
  larecomp::online::ActivatedSocket activated_tcp = larecomp::online::kNoActivatedSocket;
  const larecomp::online::ActivatedSockets inherited = larecomp::online::InheritedListenSockets();
  if (inherited.requested) {
    if (!inherited.error.empty()) {
      Log("socket activation: " + inherited.error);
      return 1;
    }
    bool have_udp = false;
    bool have_tcp = false;
    for (const auto s : inherited.sockets) {
      if (!larecomp::online::ActivatedSocketIsIpv4(s)) {
        Log("socket activation: inherited socket is not IPv4");
        return 1;
      }
      if (larecomp::online::ActivatedSocketIsDatagram(s) && !have_udp) {
        g_sock = s;
        have_udp = true;
      } else if (larecomp::online::ActivatedSocketIsListeningTcp(s) && !have_tcp) {
        activated_tcp = s;
        have_tcp = true;
      } else {
        Log("socket activation: unexpected or non-listening inherited socket");
        return 1;
      }
    }
    if (!have_udp || !have_tcp) {
      Log("socket activation: expected one UDP and one TCP socket");
      return 1;
    }
    Log("socket activation: using inherited UDP and TCP sockets");
  } else {
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(bind_to.host_order);
    if (g_sock == INVALID_SOCKET || bind(g_sock, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
#if defined(_WIN32)
      const int socket_error = WSAGetLastError();
#else
      const int socket_error = errno;
#endif
      Log("cannot bind UDP " + bind_to.text + ":" + std::to_string(port) +
          " (error " + std::to_string(socket_error) + ")");
      return 1;
    }
  }
#if defined(_WIN32)
  {
    // A probe to a dead relay comes back as ICMP unreachable; without this
    // the next recvfrom fails with WSAECONNRESET.
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(g_sock, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
  }
#endif
  uint16_t bound_port = port;
  {
    sockaddr_in bound{};
    socklen_t bound_len = sizeof(bound);
    if (getsockname(g_sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0)
      bound_port = ntohs(bound.sin_port);
  }
  Log(std::string("master server ") + larecomp::online::kServerVersion +
      ": announces on UDP " + std::to_string(bound_port) + ", list on http://<this host>:" +
      std::to_string(bound_port) + "/servers");
  if (inherited.requested)
    Log("bind: inherited UDP and TCP sockets from socket activation");
  else
    Log("bind: " + bind_to.text + (bind_to.any ? " (every interface)" : bind_to.loopback ? " (this machine only)" : "") +
        ", from " + bind_to.source);
  if (g_accept_announce_from) Log("announce allowlist: " + std::string(accept_announce_option));
  Log("nick registry: " + std::to_string(registry.size()) +
      " nick(s); relays that check nicks set identity_master_key = \"" + master_pub +
      "\" in server.toml");

  larecomp::master_admin::Hidden().Open(std::filesystem::path(id_config.dir) / "master_hidden_relays.txt");
  larecomp::master_admin::Admin admin;  // stopped and joined when main returns
  if (admin_port > 0) {
    std::string admin_error;
    if (!admin.Start(static_cast<uint16_t>(admin_port), std::filesystem::path(id_config.dir), CopyListing, &registry,
                     &g_stop, &admin_error)) {
      Log("admin panel: " + admin_error);
      return 1;
    }
    Log("admin panel on http://127.0.0.1:" + std::to_string(admin_port) + "/ (this machine only); key in " +
        id_config.dir + "master_admin.key");
  }
  std::thread udp(UdpLoop);
  std::vector<std::thread> resolvers;
  for (size_t i = 0; i < kResolverThreads; ++i) resolvers.emplace_back(ResolveLoop);

  std::string error;
  auto handler = [&](const rmr::net::HttpRequest& req, rmr::net::HttpResponse& res) {
    HandleMasterHttp(req, res, registry, master_pub, started);
  };
  const bool served = activated_tcp != larecomp::online::kNoActivatedSocket
      ? rmr::net::ServeOnSocket(static_cast<std::intptr_t>(activated_tcp), handler, g_stop,
                                &error, http_per_ip, rmr::net::kServerReadTimeoutMs,
                                kMaxIdentityRequestBytes, http_body_budget)
      : rmr::net::Serve(port, handler, g_stop, &error, bind_to.host_order, http_per_ip,
                        rmr::net::kServerReadTimeoutMs, kMaxIdentityRequestBytes, http_body_budget);
  if (!served) Log("cannot serve HTTP on TCP " + std::to_string(bound_port) + ": " + error);
  g_stop.store(true);
  g_resolve_cv.notify_all();
  udp.join();
  for (std::thread& t : resolvers) t.join();
  const bool saved = registry.SaveNow();
  if (!saved) Log("nick registry: cannot save on shutdown");
  MASTER_CLOSESOCK(g_sock);
  return served && saved ? 0 : 1;
}

// LARecomp — online matchmaker + packet relay for System Link.
//
// Two roles:
//  1. Session directory: hosts register their advertised game; clients query.
//  2. Relay: forwards emulated LAN broadcast/unicast game packets between peers
//     (loopback broadcast can't cross processes; this makes it work over WANs
//     too). Each peer is assigned a unique VIRTUAL IP used as its identity.
//
// The wire protocol is fixed (larecomp_net_protocol.h, byte-identical to the SDK's
// mcla_online_protocol.h). Everything in this file is server-internal.
//
// Identity. The game caches its own address (the vip) in its XNADDR for the
// whole run, so a vip must never change while a game is running. A peer is
// keyed by the session id its client sends in every register and heartbeat,
// not by its ip:port:
//  - NAT / VPN port change: the same session id from a new ip:port is the same
//    peer with the same vip; only the return address moves.
//  - Relay restart or a long outage: the client keeps heartbeating with the vip
//    it already has, and the relay adopts it back. Fresh vips come from a
//    counter persisted in relay_state.txt next to the exe, so a vip handed out
//    before a restart is never given to anyone else after it.
//  - Relay packets from an address that has not identified itself are dropped
//    (its next heartbeat, at most ~5 s away, identifies it) instead of minting
//    a new peer with a new vip.
//
// Rooms. A room is the set of peers that exchanged game data (unicast on any
// port but the discovery port 1001) in the last kLinkTtlMs, so it splits by
// itself when that traffic stops. LAN discovery never groups anyone: every
// host answers every finder, which says nothing about who plays with whom.
// Rooms scope in-game broadcasts and group the dashboard.
//
// Server browser. The relay describes itself (server.toml next to the exe:
// name, description, region, tags, icon) and its rooms to the in-game server
// browser, and announces itself to the master server so it gets listed there
// (../protocol/browser_protocol.h). It also serves the mods it plays
// with (mods/ next to the exe) over HTTP, so players can fetch them.
//
// Build: the larecomp_relay_server CMake target, or standalone
//        clang++ -O2 -std=c++17 relay_server.cpp -x c++ ../../../../thirdparty/monocypher/monocypher.c
//                -o larecomp-server.exe
//        (Windows / Winsock2 via the pragma below, or POSIX).
//
// Nicks. With identity_master_key in server.toml a gamertag only gets in from
// an IP that proved it owns it (../protocol/identity_protocol.h): the register
// of anyone else gets no ack, so their game finds no server.

#define _CRT_SECURE_NO_WARNINGS
#include "../protocol/chat_protocol.h"
#include "../protocol/larecomp_net_protocol.h"
#include "../protocol/identity_protocol.h"
#include "friends_service.h"
#include "relay_link.h"
#include "vote_kick.h"
#include "car_market.h"
#include "relay_dashboard.h"
#include "../protocol/browser_protocol.h"
#include "../online_version.h"
#include "../bind_address.h"
#include "../http_connections.h"
#include "../socket_safety.h"
#include "../durable_file.h"
#include "../log_address.h"
#include "../log_writer.h"
#include "relay_admin_key.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <condition_variable>
#include <cstdio>
#include <sstream>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <cstdarg>
#include <ctime>
#include <mutex>
#include <numeric>
#include <optional>
#include <random>
#include <set>
#include <thread>
#include <vector>

#ifndef LARECOMP_SERVER_VERSION
#define LARECOMP_SERVER_VERSION "unknown"
#endif

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
using socket_t = SOCKET;
#define LARECOMP_CLOSESOCK closesocket
#define LARECOMP_LASTERR WSAGetLastError()
// Defined in mstcpip.h; declare it here so we don't depend on that header.
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netdb.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
#ifndef INVALID_SOCKET
#define INVALID_SOCKET (-1)
#endif
#ifndef SOCKET_ERROR
#define SOCKET_ERROR (-1)
#endif
#define LARECOMP_CLOSESOCK ::close
#define LARECOMP_LASTERR errno
#endif

using namespace larecomp::net;

namespace {

constexpr const char* kServerVersion = LARECOMP_SERVER_VERSION;
constexpr const char* kServiceName = "relay";

std::atomic<bool> g_log_full_addresses{false};

// Runtime state shared with the HTTP thread and the signal handler.
std::atomic<bool> g_drain_active{false};
std::atomic<bool> g_shutting_down{false};
std::atomic<bool> g_mods_stopped{false};
std::atomic<bool> g_http_stopped{false};
std::atomic<bool> g_announce_stopped{false};
volatile sig_atomic_t g_stop_requested = 0;
volatile sig_atomic_t g_signal_drain = 0;
std::atomic<int64_t> g_identity_reload_ms{5000};
std::atomic<int> g_status_peers{0};
std::atomic<int> g_status_hosts{0};
std::atomic<int> g_status_active_rooms{0};
std::atomic<uint64_t> g_status_version_refused{0};
// The link to another relay, for /status: 0 none, 1 hub down, 2 hub up, 3 spoke down, 4 spoke up.
std::atomic<int> g_status_link{0};
int64_t g_started_unix = 0;
size_t g_http_per_ip = 16;
std::string g_dir;  // data directory, with a trailing slash
std::mutex g_config_mtx;
bool g_have_applied_config = false;
bool g_toml_configured = false;
std::string g_last_config_error;
std::string g_icon_file = "relay_icon.png";
std::string g_identity_names_raw;

struct ReloadSignature {
  bool found = false;
  uint64_t size = 0;
  int64_t mtime = 0;
  uint64_t hash = 0;
};
ReloadSignature g_last_seen_sig;
bool g_have_last_seen_sig = false;
ReloadSignature g_last_warned_sig;
bool g_have_warned_sig = false;

// Timing constants (also used to seed the test overrides below).
constexpr int64_t kRoomRecomputeMs = 250;
// A host that sends one heartbeat or register without is_host stays in the
// host set for this long (the protected-rooms design uses the same grace).
constexpr int64_t kHostGraceMs = 15000;
// A unicast on the discovery port counts as a reply to a search only if the
// destination peer searched within this window.
constexpr int64_t kSearchReplyWindowMs = 2000;
// Replies up to this long after a search still count in the delay buckets.
constexpr int64_t kSearchReplyDelayMaxMs = 10000;
constexpr int64_t kKickCooldownMs = 30000;
constexpr int64_t kShadowLogMs = 60000;
// The LAN discovery port: broadcasts on it go to every host (the peers that
// answer LAN searches), and a unicast to it is a host answering a finder.
constexpr uint16_t kDiscoveryPort = 1001;
// What the nick check left for an address and name: the player's key, and the ticket that vouched for it.
struct Proof {
  larecomp::friends::Id id{};
  larecomp::identity::Ticket ticket{};
};

// How long a game-data link keeps two peers in the same room after its last
// packet. Players in one session trade keepalives far more often than this.
constexpr int64_t kLinkTtlMs = 20000;
// Two players are together for a vote to kick once they have traded game data for
// this long. A game that only looks at a room, or tries to join it, does so for less.
constexpr int64_t kSettledMs = 30000;
// The room list counts a player, and the room's chat reaches one, once both sides
// have gone on trading game data this long after they first did. A join that the
// host turns down is over well before that.
constexpr int64_t kTogetherMs = 10000;
// A host counts as live if it answered a LAN search this recently, or has
// players in its room. A game that already left its session keeps advertising
// itself as host, so this is what tells a real session from a stale one.
constexpr int64_t kHostReplyTtlMs = 90000;
// After a host answers a finder's LAN search, the two reach each other with
// in-game broadcasts (ports other than 1001) for this long, without joining a
// room. Covers whatever the join handshake broadcasts before the first
// unicast; the old relay got that by merging rooms on the discovery reply.
constexpr int64_t kLanReachMs = 30000;

#ifdef LARECOMP_RELAY_TESTING
void (*g_test_packet_hook)(uint8_t) = nullptr;
void (*g_test_mods_hook)() = nullptr;
void (*g_test_http_hook)() = nullptr;
void (*g_test_peer_hook)() = nullptr;
std::atomic<uint64_t> g_test_bcast_peer_visits{0};
std::atomic<uint64_t> g_test_budget_drops[5] = {};
std::atomic<uint64_t> g_test_index_errors{0};
std::atomic<uint64_t> g_test_last_removed_sid{0};
std::atomic<uint64_t> g_test_removed_count{0};
std::atomic<int64_t> g_test_reach_entries{0};
std::atomic<uint64_t> g_test_recompute_count{0};
std::atomic<int64_t> g_test_last_recompute_ms{0};
std::atomic<int64_t> g_test_recompute_ms{kRoomRecomputeMs};
std::atomic<int64_t> g_test_host_grace_ms{kHostGraceMs};
std::atomic<int64_t> g_test_link_ttl_ms{kLinkTtlMs};
std::atomic<int64_t> g_test_settled_ms{kSettledMs};
std::atomic<int64_t> g_test_together_ms{kTogetherMs};
std::atomic<int64_t> g_test_lan_reach_ms{kLanReachMs};
std::atomic<int64_t> g_test_session_timeout_ms{static_cast<int64_t>(kSessionTimeoutSec) * 1000};
std::atomic<int64_t> g_test_kick_cooldown_ms{kKickCooldownMs};
std::atomic<int64_t> g_test_shadow_log_ms{kShadowLogMs};
std::atomic<int64_t> g_test_now_offset_ms{0};
#endif
#ifdef LARECOMP_RELAY_TESTING
std::atomic<int> g_test_stateless_cap{20000};
std::atomic<uint64_t> g_test_evictions{0};
std::atomic<int64_t> g_test_evict_min_age_ms{5000};
#endif

// How a LAN search on port 1001 reaches peers. all = every peer (the old
// behaviour), shadow = route as all and count what hosts-only would miss,
// hosts = only peers advertised as hosts.
enum class SearchRouting { kAll = 0, kShadow = 1, kHosts = 2 };

const char* SearchRoutingName(SearchRouting r) {
  switch (r) {
    case SearchRouting::kShadow: return "shadow";
    case SearchRouting::kHosts: return "hosts";
    default: return "all";
  }
}

// Shadow search-routing counters, always published in /status. They only move
// while search_routing = "shadow". All are aggregate counts; no addresses or
// payload contents are kept.
constexpr uint8_t kPort1001LenBuckets = 5;
constexpr int kShadowSearchSlots = 8;
std::atomic<uint64_t> g_port1001_broadcasts{0};
std::atomic<uint64_t> g_port1001_broadcasts_with_host{0};
std::atomic<uint64_t> g_port1001_broadcasts_by_hosts{0};
std::atomic<uint64_t> g_port1001_len_buckets[kPort1001LenBuckets] = {};
std::atomic<uint64_t> g_search_answered_by_host{0};
std::atomic<uint64_t> g_search_answered_by_non_host{0};
std::atomic<uint64_t> g_search_replies_from_hosts{0};
std::atomic<uint64_t> g_search_replies_from_non_hosts{0};
std::atomic<uint64_t> g_non_host_unicasts_to_searcher{0};
std::atomic<uint64_t> g_search_reply_delay[3] = {};  // <500 ms, <2 s, <=10 s
std::atomic<int> g_search_routing_mode{0};

uint8_t Port1001LenBucket(uint16_t len) {
  if (len == 0) return 0;
  if (len <= 15) return 1;
  if (len <= 63) return 2;
  if (len <= 255) return 3;
  return 4;
}

// 0 = under 500 ms, 1 = 500..2000 ms inclusive, 2 = 2001..10000 ms.
// -1 is older than the whole 10 s role window.
int SearchReplyDelayBucket(int64_t delay) {
  if (delay < 0) return -1;
  if (delay < 500) return 0;
  if (delay <= kSearchReplyWindowMs) return 1;
  if (delay <= kSearchReplyDelayMaxMs) return 2;
  return -1;
}
// Vip range. 10.0.0.1 is never handed out fresh (see VipAllocatable).
constexpr uint32_t kVipFirst = 0x0A000002;
constexpr uint32_t kVipLast = 0x0AFFFFFE;
constexpr uint32_t kVipBlockSize = 256;
// A register from an unknown address only becomes a peer once that address
// echoes a ping: a forged source address never sees the ping, so it can
// neither take a vip nor pose as someone else. Caps keep a flood of forged
// registers from growing the tables; at a cap the oldest unproven address
// gives way, so a newcomer is only shut out if a whole table's worth of
// forged registers arrives before its pong does. The per-IP cap is wide
// because every player behind one tunnel or NAT shares an IP.
constexpr size_t kMaxPending = 4096;
constexpr int kMaxPendingPerIp = 256;
constexpr int64_t kPendingTtlMs = 5000;
constexpr int64_t kPendingPingMs = 250;  // at most one ping per pending address this often
constexpr size_t kMaxPeers = 4096;
// A peer younger than this is not dropped to make room at the per-address cap.
constexpr int64_t kEvictMinAgeMs = 5000;
// A known session id from a new address only moves the peer there if its old
// address stays silent through this many ms of pings (a real NAT rebind); a
// game that still answers at the old address keeps it.
constexpr int64_t kMoveProbeMs = 1500;
constexpr int64_t kMoveProbeEveryMs = 500;
constexpr int64_t kMoveRefusedMs = 10000;  // registers from a refused claimant are ignored this long
// Another session id on an address whose game heartbeated this recently is
// ignored: the game there is alive (heartbeats come every 5 s).
constexpr int64_t kIncumbentFreshMs = 7000;
constexpr int64_t kReplacedMemoryMs = 60000;   // a replaced game may come back and undo it
constexpr int64_t kContestedMs = 300000;       // after that, only its session id is taken there
constexpr int kQueriesPerPeerPerSec = 10;

// The host list is one datagram. Games up to 1.0.3 receive into 1489 bytes, so
// three rooms (1232 bytes) is the most they can take.
constexpr size_t kRoomListMaxBytes = 1232;
constexpr int kRoomListMax = static_cast<int>((kRoomListMaxBytes - sizeof(ListMsg)) / sizeof(SessionInfo));
static_assert(kRoomListMax == 3, "the host list holds three rooms");

// How long a picked room stays first in a player's host lists.
constexpr int64_t kTargetHintMs = 60000;

// Which rooms go in one player's host list. A room with company and a place
// left gets a player into a game soonest, a player alone is next, and a full
// room can't be joined.
enum RoomTier { kRoomActive = 0, kRoomAlone = 1, kRoomFull = 2, kRoomTiers = 3 };
// Every this many lists, one place goes to a player alone even when active
// rooms could fill them all.
constexpr uint32_t kRoomListAloneEvery = 3;

// Scatters a number, so that the turns below have no period a caller can fall into step with.
inline uint32_t ScatterTurn(uint32_t x) {
  x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
  x = (x ^ (x >> 13)) * 0xC2B2AE35u;
  return x ^ (x >> 16);
}

// Appends up to `count` of `rooms`, starting further along at each turn.
template <class T>
void TakeInTurn(const std::vector<T>& rooms, size_t count, uint32_t turn, std::vector<T>& out) {
  const size_t n = rooms.size();
  count = (std::min)(count, n);
  if (!count) return;
  // A step of `count` shows other rooms on the next search, and when they all
  // fit, a step of one changes which is first. Each round through
  // the rooms starts somewhere else, so a caller that asks only every few turns
  // (a game may ask for the list for more than its search) still sees them all.
  const size_t step = count < n ? count : 1;
  const uint32_t round = static_cast<uint32_t>(n / std::gcd(n, step));
  const size_t start = (static_cast<size_t>(turn % round) * step + ScatterTurn(turn / round)) % n;
  for (size_t i = 0; i < count; ++i) out.push_back(rooms[(start + i) % n]);
}

// The list, best first: up to `places` rooms of the three tiers. `turn` counts
// the lists this player has been sent.
template <class T>
std::vector<T> PickRooms(const std::array<std::vector<T>, kRoomTiers>& tiers, size_t places,
                         uint32_t turn) {
  std::vector<T> out;
  const uint32_t block = turn / kRoomListAloneEvery;  // one kept place in each
  const bool keep_one = places > 1 && tiers[kRoomActive].size() >= places &&
                        !tiers[kRoomAlone].empty() &&
                        turn % kRoomListAloneEvery == ScatterTurn(block) % kRoomListAloneEvery;
  TakeInTurn(tiers[kRoomActive], places - (keep_one ? 1 : 0), turn, out);
  TakeInTurn(tiers[kRoomAlone], places - out.size(), keep_one ? block : turn, out);
  TakeInTurn(tiers[kRoomFull], places - out.size(), turn, out);
  return out;
}
constexpr size_t kMaxSeenFlows = 2048;
constexpr int64_t kBudgetLogMs = 5000;

// Relayed-traffic classes, each with its own budget and peak counter.
// The last two are not per-peer classes: kClassIp is the budget every peer of
// one IPv4 address shares, kClassFanout the one for all broadcast copies the
// relay sends. A packet over either is counted against its sender.
enum TrafficClass {
  kClassAll = 0,
  kClassDiscovery = 1,
  kClassUnanswered = 2,
  kClassIp = 3,
  kClassFanout = 4,
  kClassCount = 5
};

int64_t RecomputeMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_recompute_ms.load(std::memory_order_relaxed);
#else
  return kRoomRecomputeMs;
#endif
}
int64_t HostGraceMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_host_grace_ms.load(std::memory_order_relaxed);
#else
  return kHostGraceMs;
#endif
}
int64_t LinkTtlMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_link_ttl_ms.load(std::memory_order_relaxed);
#else
  return kLinkTtlMs;
#endif
}
int64_t SettledMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_settled_ms.load(std::memory_order_relaxed);
#else
  return kSettledMs;
#endif
}
int64_t TogetherMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_together_ms.load(std::memory_order_relaxed);
#else
  return kTogetherMs;
#endif
}
int64_t LanReachMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_lan_reach_ms.load(std::memory_order_relaxed);
#else
  return kLanReachMs;
#endif
}
int64_t SessionTimeoutMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_session_timeout_ms.load(std::memory_order_relaxed);
#else
  return kSessionTimeoutSec * 1000;
#endif
}
int64_t KickCooldownMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_kick_cooldown_ms.load(std::memory_order_relaxed);
#else
  return kKickCooldownMs;
#endif
}
int64_t EvictMinAgeMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_evict_min_age_ms.load(std::memory_order_relaxed);
#else
  return kEvictMinAgeMs;
#endif
}
int64_t ShadowLogMs() {
#ifdef LARECOMP_RELAY_TESTING
  return g_test_shadow_log_ms.load(std::memory_order_relaxed);
#else
  return kShadowLogMs;
#endif
}

// Token bucket refilled at `limit` tokens a second. It holds at least `limit`
// tokens, and enough room for one packet's copy count so a single broadcast to
// more recipients than the per-second limit still goes out once and is then
// charged at the sustained copy rate.
struct Bucket {
  double tokens = 1e18;  // clamped to the capacity on the first refill (starts full)
  int64_t last_ms = 0;

  bool TakeCopies(int limit, int64_t now, uint32_t copies) {
    if (limit <= 0) return true;  // 0 = no limit
    if (copies == 0) copies = 1;
    if (last_ms != 0 && now > last_ms) tokens += static_cast<double>(now - last_ms) * limit / 1000.0;
    last_ms = now;
    const double capacity = (std::max)(static_cast<double>(limit), static_cast<double>(copies));
    if (tokens > capacity) tokens = capacity;
    if (tokens < static_cast<double>(copies)) return false;
    tokens -= static_cast<double>(copies);
    return true;
  }

  // Charge the copies left after a packet's single base token was taken
  // before the recipient scan. A packet whose copy count is larger than the
  // limit is allowed once and carries its excess as debt, so the sustained
  // rate stays at `limit` copies a second.
  bool TakeRemainingCopies(int limit, int64_t now, uint32_t copies) {
    if (limit <= 0 || copies == 0) return true;
    if (last_ms != 0 && now > last_ms) tokens += static_cast<double>(now - last_ms) * limit / 1000.0;
    last_ms = now;
    if (copies >= static_cast<uint32_t>(limit)) {
      tokens -= static_cast<double>(copies);
      return true;
    }
    if (tokens > limit) tokens = limit;
    if (tokens < static_cast<double>(copies)) {
      tokens -= static_cast<double>(copies);  // a dropped attempt pays as debt too
      return false;
    }
    tokens -= static_cast<double>(copies);
    return true;
  }

  bool Take(int limit, int64_t now) { return TakeCopies(limit, now, 1); }
};

struct ChatLine {
  char name[larecomp::chat::kNameMax + 1] = {};
  std::string text;
};

struct Peer;
// Room sizes as find()/end() lookups, with the shape of a map from room to count.
struct RoomSizes {
  struct Entry {
    int second = 0;
    bool found = false;
    const Entry* operator->() const { return this; }
    friend bool operator==(const Entry& a, const Entry& b) { return a.found == b.found; }
    friend bool operator!=(const Entry& a, const Entry& b) { return a.found != b.found; }
  };
  const std::unordered_map<uint32_t, std::vector<Peer*>>* members = nullptr;
  Entry find(uint32_t room) const {
    auto it = members->find(room);
    if (it == members->end()) return {};
    return {static_cast<int>(it->second.size()), true};
  }
  Entry end() const { return {}; }
};

struct Peer {
  bool version_one = false;
  sockaddr_in addr{};       // control socket address (where we send to this peer)
  uint64_t sid = 0;         // the client's session id: this peer's identity
  uint32_t virtual_ip = 0;  // assigned identity (host order)
  uint32_t room = 0;        // lowest vip among the peers it trades game data with
  uint32_t together = 0;    // the same from links that have lasted TogetherMs() only
  SessionInfo info{};       // last registered session (is_host says if advertised)
  int64_t last_seen_ms = 0;
  int64_t connect_ms = 0;   // first seen (for the "connected for" column)
  int64_t lan_reply_ms = 0; // last time it answered a LAN search (0 = never)
  int64_t host_grace_until_ms = 0;  // keep advertising host through a stray is_host=0
  int64_t last_search_ms = 0;       // last port-1001 broadcast (shadow)
  uint32_t bcast_mark = 0;          // per-broadcast duplicate-target mark
  struct ShadowSearchSlot {
    int64_t sent_ms = 0;
    bool host_replied = false;
    bool non_host_replied = false;
  };
  ShadowSearchSlot shadow_search[kShadowSearchSlots];
  uint8_t shadow_search_next = 0;
  uint64_t rx_pkts = 0, tx_pkts = 0, rx_bytes = 0, tx_bytes = 0;  // relay counters
  int rtt_ms = -1;          // last measured round trip (ms); -1 = unknown
  uint64_t ping_token = 0;  // token of the outstanding RTT probe
  int64_t ping_sent_ms = 0; // when that probe was sent
  int64_t last_hb_ms = 0;   // last accepted register / heartbeat carrying this sid
  int64_t query_sec = 0;    // host-list answers in the current second
  int query_n = 0;
  uint32_t list_turn = 0;    // host lists sent: moves this player on through the rooms
  bool list_seeded = false;  // list_turn has its starting point
  int64_t hinted_join = -1;  // number of the friends join that last picked a room
  // Relayed traffic per class (TrafficClass): budgets, and the packets offered
  // in the current second and the busiest second since connect.
  Bucket budget[kClassCount];
  int64_t win_sec = 0;
  uint32_t win_pkts[kClassCount] = {};
  uint32_t peak_pkts[kClassCount] = {};
  uint64_t over_budget[kClassCount] = {};  // dropped since the last budget log line
  int64_t last_budget_log_ms = 0;
  // Lobby chat (protocol/chat_protocol.h): the duplicate and rate rules for
  // this player's lines, and the lines waiting to be acknowledged by it.
  larecomp::chat::Intake chat_in;
  larecomp::chat::Outbox<ChatLine> chat_out;
  struct EarlyLine {
    uint64_t sender;
    int64_t linked_at;
    ChatLine line;
  };
  std::vector<EarlyLine> early;
  bool chat_seeded = false;
  int64_t chat_hold_ms = 0;  // nothing is sent before this: spreads a line to many players
  Bucket friends_budget;  // friends messages (protocol/friends_protocol.h)
  Bucket roster_budget, start_budget;
  uint32_t vote_room = 0;
  Bucket vote_budget;     // votes to kick (protocol/vote_protocol.h)
  Bucket market_budget;   // cars for sale (protocol/car_market_protocol.h)
  uint32_t registered_version = 0;
  int64_t votes_until = 0;
  bool CanVote(int64_t now) const { return registered_version >= 3 && now < votes_until; }
  int64_t kept_out_told_ms = 0;  // last time it was told a room keeps it out
};

// A register / heartbeat from an address that has not echoed a ping yet.
struct Pending {
  SessionInfo info{};
  bool is_register = false;
  uint64_t token = 0;
  uint64_t seq = 0;  // tells this entry from a later one for the same address
  int64_t first_ms = 0;
  int64_t last_ping_ms = 0;
};

// Arrival order of pending entries, oldest first: {KeyOf(addr), Pending::seq}.
// An entry whose address is gone from the table, or back with another seq, is
// skipped when it reaches the front.
using PendingOrder = std::deque<std::pair<uint64_t, uint64_t>>;

struct IpPending {
  int live = 0;        // entries of this IP in the pending table
  PendingOrder order;  // their arrival order
};

// A known session id that showed up at a new (already ping-proven) address,
// waiting to see whether its old address is still alive.
struct MoveProbe {
  sockaddr_in new_addr{};
  SessionInfo info{};
  bool is_register = false;
  int64_t start_ms = 0;
  int probes = 0;
};

// The game an address carried before another session id replaced it.
struct Replaced {
  uint64_t old_sid = 0;
  uint32_t old_vip = 0;
  int64_t when_ms = 0;
};

// Strings from the wire end in a NUL and the prop count stays in its array
// before a SessionInfo is stored or handed to anyone.
void SanitizeSession(SessionInfo& s) {
  s.name[sizeof(s.name) - 1] = 0;
  s.gamertag[sizeof(s.gamertag) - 1] = 0;
  if (s.prop_count > kMaxSessionProps) s.prop_count = kMaxSessionProps;
}

// The online number the SDK writes into SessionInfo.props; missing/0 is the baseline.
uint32_t SessionOnlineVersion(const SessionInfo& s) {
  for (uint16_t i = 0; i < s.prop_count && i < kMaxSessionProps; ++i) {
    if (s.props[i].id == larecomp::online_version::kOnlineVersionPropId)
      return larecomp::online_version::EffectiveVersion(s.props[i].value);
  }
  return larecomp::online_version::kBaseline;
}

// Reserved SDK properties (online version and room marker) never leave the relay.
void StripReservedSessionProps(SessionInfo& s) {
  larecomp::online_version::StripReservedProps(s.props, &s.prop_count);
}

int64_t NowMs() {
  using namespace std::chrono;
  const int64_t base = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
#ifdef LARECOMP_RELAY_TESTING
  return base + g_test_now_offset_ms.load(std::memory_order_relaxed);
#else
  return base;
#endif
}

void OnStopSignal(int sig) {
  if (sig == SIGTERM || sig == SIGINT) {
    g_stop_requested = 1;
#ifdef SIGUSR1
  } else if (sig == SIGUSR1) {
    g_signal_drain = 1;
#endif
  }
}

void InstallSignalHandlers() {
  std::signal(SIGTERM, OnStopSignal);
  std::signal(SIGINT, OnStopSignal);
#ifdef SIGUSR1
  std::signal(SIGUSR1, OnStopSignal);
#endif
}

int64_t ProcessId() {
#ifdef _WIN32
  return static_cast<int64_t>(GetCurrentProcessId());
#else
  return static_cast<int64_t>(getpid());
#endif
}

void LogInfo(const char* fmt, ...) {
  const std::time_t t = std::time(nullptr);
  std::tm local{};
#if defined(_WIN32)
  const bool have_time = localtime_s(&local, &t) == 0;
#else
  const bool have_time = localtime_r(&t, &local) != nullptr;
#endif
  char time_str[32]{};
  if (have_time) std::strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", &local);

  // stdout is unbuffered, so every separate print is its own write: format the
  // whole line first and write it once.
  char stack[1024];
  va_list args;
  va_start(args, fmt);
  va_list again;
  va_copy(again, args);
  const int want = std::vsnprintf(stack, sizeof(stack), fmt, args);
  va_end(args);
  std::string line = std::string("[") + time_str + "] [mcla-server] ";
  if (want >= 0 && static_cast<size_t>(want) < sizeof(stack)) {
    line.append(stack, static_cast<size_t>(want));
  } else if (want >= 0) {
    std::string big(static_cast<size_t>(want) + 1, '\0');
    std::vsnprintf(&big[0], big.size(), fmt, again);
    line.append(big.data(), static_cast<size_t>(want));
  }
  va_end(again);
  larecomp::online::WriteLog(line);
}

void LogAdminAction(bool ban, const std::string& ip) {
  LogInfo("admin %s %s\n", ban ? "BAN" : "KICK",
          larecomp::online::LogAddress(ip, g_log_full_addresses.load()).c_str());
}

std::mutex g_drain_wake_mtx;
std::condition_variable g_drain_wake;

void RequestDrain() {
  if (!g_drain_active.exchange(true)) {
    std::lock_guard<std::mutex> lock(g_drain_wake_mtx);
    g_drain_wake.notify_all();
  }
}

uint64_t KeyOf(const sockaddr_in& a) {
  return (static_cast<uint64_t>(a.sin_addr.s_addr) << 16) | a.sin_port;
}

void IpToStr(uint32_t net_ip, char* out, size_t n) {
  in_addr a;
  a.s_addr = net_ip;
  inet_ntop(AF_INET, &a, out, n);
}

std::string AddrStr(const sockaddr_in& a) {
  char ip[64];
  IpToStr(a.sin_addr.s_addr, ip, sizeof(ip));
  return larecomp::online::LogAddress(std::string(ip) + ":" + std::to_string(ntohs(a.sin_port)),
                                     g_log_full_addresses.load());
}

// Vips are host order; print all four octets (past 10.0.0.255 the last one
// alone is ambiguous).
std::string VipStr(uint32_t vip) {
  char b[20];
  std::snprintf(b, sizeof(b), "%u.%u.%u.%u", (vip >> 24) & 0xFF, (vip >> 16) & 0xFF,
                (vip >> 8) & 0xFF, vip & 0xFF);
  return b;
}

bool InVipRange(uint32_t v) {
  return (v & 0xFF000000u) == 0x0A000000u && (v & 0x00FFFFFFu) != 0;
}

// Addresses never handed out fresh, because the client mishandles them:
//  - low byte 0xFF: its sendto treats any x.x.x.255 as a LAN broadcast;
//  - low byte 0x00: network address;
//  - low 16 bits 0x0001: the client builds its fake MAC (abEnet) from the low
//    16 bits of its address, and a client that started offline uses 127.0.0.1,
//    which gives the same MAC as 10.x.0.1.
// A vip a client already carries is adopted even if it is one of these:
// changing it would strand that game.
bool VipAllocatable(uint32_t v) {
  if (!InVipRange(v) || v > kVipLast) return false;
  uint32_t lo = v & 0xFF;
  if (lo == 0x00 || lo == 0xFF) return false;
  if ((v & 0xFFFF) == 0x0001) return false;
  return true;
}

uint64_t LinkKey(uint32_t a, uint32_t b) {
  return a < b ? (static_cast<uint64_t>(a) << 32) | b : (static_cast<uint64_t>(b) << 32) | a;
}

struct GameLink {
  int64_t first_ms = 0, last_ms = 0;
  void Answer(int64_t now, int64_t previous) {
    if (!last_ms || now - last_ms > LinkTtlMs() || now - previous > LinkTtlMs()) first_ms = now;
    last_ms = now;
  }
};

template<class Map>
void DropEdges(Map& edges, uint32_t vip) {
  std::erase_if(edges, [vip](const auto& kv) { return uint32_t(kv.first >> 32) == vip || uint32_t(kv.first) == vip; });
}

// Allocator state, persisted so a relay restart keeps counting from where it
// stopped instead of handing out vips that running games still hold.
std::string g_state_path;
uint32_t g_vip_first = kVipFirst;
uint32_t g_vip_last = kVipLast;

bool VipInConfiguredRange(uint32_t v) {
  return v >= g_vip_first && v <= g_vip_last;
}

bool SaveState(uint32_t next_vip) {
  if (!g_state_path.empty() && larecomp::online::DurableWrite(
          g_state_path, "next_vip " + std::to_string(next_vip) + "\n")) return true;
  LogInfo("cannot save relay state %s\n", g_state_path.c_str());
  return false;
}

bool LoadState(bool* loaded, uint32_t* next_vip) {
  namespace fs = std::filesystem;
  *loaded = false;
  *next_vip = g_vip_first;
  const fs::path path = g_state_path, backup = g_state_path + ".bak";
  std::error_code ec;
  const bool primary_exists = fs::exists(path, ec);
  if (ec) return false;
  const bool backup_exists = fs::exists(backup, ec);
  if (ec) return false;
  if (!primary_exists && !backup_exists) return true;
  auto read = [&](const fs::path& file, bool* range_error) {
    *range_error = false;
    std::ifstream in(file);
    std::string name;
    unsigned value = 0;
    if (!(in >> name >> value) || name != "next_vip" || !InVipRange(value)) return false;
    in >> std::ws;
    if (!in.eof()) return false;
    if (!VipInConfiguredRange(value)) {
      *range_error = true;
      return false;
    }
    *next_vip = value;
    return true;
  };
  bool primary_range_error = false;
  const bool primary_ok = primary_exists && read(path, &primary_range_error);
  if (primary_range_error) {
    LogInfo("relay state %s: next_vip is outside this relay's vip_range\n", path.string().c_str());
    return false;
  }
  if (!primary_ok) {
    bool backup_range_error = false;
    if (!backup_exists || !read(backup, &backup_range_error)) {
      if (backup_range_error)
        LogInfo("relay state %s: next_vip is outside this relay's vip_range\n", backup.string().c_str());
      LogInfo("cannot load relay state %s or %s\n", path.string().c_str(), backup.string().c_str());
      return false;
    }
    if (!larecomp::online::DurableWrite(path, "next_vip " + std::to_string(*next_vip) + "\n", false, false)) {
      LogInfo("cannot restore relay state %s from %s\n", path.string().c_str(), backup.string().c_str());
      return false;
    }
    LogInfo("restored relay state %s from %s\n", path.string().c_str(), backup.string().c_str());
  }
  *loaded = true;
  return true;
}

// "first last" / "first, last" / "first-last" / "first..last" (10.x.x.x).
bool ParseVipRange(const std::string& text, uint32_t* first, uint32_t* last) {
  namespace bd = larecomp::online::bind_detail;
  const std::string s(bd::Trim(text));
  if (s.empty()) return false;
  size_t sep = std::string::npos;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == ' ' || s[i] == '\t' || s[i] == ',' || s[i] == '-') {
      sep = i;
      break;
    }
  }
  if (sep == std::string::npos) {
    const size_t dots = s.find("..");
    if (dots == std::string::npos) return false;
    sep = dots;
  }
  const std::string a = s.substr(0, sep);
  size_t start = sep;
  if (start + 1 < s.size() && s[start] == '.' && s[start + 1] == '.')
    start += 2;
  else
    ++start;
  while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == ',' || s[start] == '-'))
    ++start;
  const std::string b = s.substr(start);
  uint32_t av = 0, bv = 0;
  if (!bd::ParseDottedQuad(a, &av) || !bd::ParseDottedQuad(b, &bv)) return false;
  if (!InVipRange(av) || !InVipRange(bv) || av > bv) return false;
  *first = av;
  *last = bv;
  return true;
}

struct VipBlock {
  uint32_t start = 0;
  uint32_t end = 0;
  uint32_t after = 0;  // persisted next value once this block is reserved
  uint32_t pos = 0;    // next address to look at inside the block
};

VipBlock PlanVipBlock(uint32_t start) {
  if (start < g_vip_first || start > g_vip_last) start = g_vip_first;
  VipBlock b;
  b.start = start;
  b.pos = start;
  const uint32_t remaining = g_vip_last - start;
  b.end = remaining < kVipBlockSize - 1 ? g_vip_last : start + kVipBlockSize - 1;
  b.after = b.end >= g_vip_last ? g_vip_first : b.end + 1;
  return b;
}

// Persists reserved vip ranges on its own thread, so handing out a new block
// during packet handling never waits for a disk flush.
class StateWriter {
 public:
  StateWriter() = default;
  ~StateWriter() { Stop(); }
  StateWriter(const StateWriter&) = delete;
  StateWriter& operator=(const StateWriter&) = delete;

  void Start() {
    if (!thread_.joinable()) thread_ = std::thread([this] { Loop(); });
  }

  uint64_t Request(uint32_t value) {
    std::lock_guard<std::mutex> lock(mtx_);
    requested_ = value;
    const uint64_t seq = ++seq_;
    cv_.notify_all();
    return seq;
  }

  bool Poll(uint64_t seq, uint32_t* value, bool* ok) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (done_seq_ < seq) return false;
    if (value) *value = done_value_;
    if (ok) *ok = done_ok_;
    return true;
  }

  void Stop() {
    {
      std::lock_guard<std::mutex> lock(mtx_);
      stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

 private:
  void Loop() {
    std::unique_lock<std::mutex> lock(mtx_);
    for (;;) {
      cv_.wait(lock, [this] { return stop_ || seq_ > done_seq_; });
      if (seq_ <= done_seq_) {
        if (stop_) return;
        continue;
      }
      const uint64_t seq = seq_;
      const uint32_t value = requested_;
      lock.unlock();
      bool ok = false;
      try {
        ok = SaveState(value);
      } catch (...) {
        ok = false;
      }
      lock.lock();
      done_seq_ = seq;
      done_value_ = value;
      done_ok_ = ok;
      cv_.notify_all();
      if (stop_ && seq_ <= done_seq_) return;
    }
  }

  std::mutex mtx_;
  std::condition_variable cv_;
  std::thread thread_;
  bool stop_ = false;
  uint32_t requested_ = 0;
  uint64_t seq_ = 0;
  uint64_t done_seq_ = 0;
  uint32_t done_value_ = 0;
  bool done_ok_ = false;
};

bool PrepareState(bool* loaded, uint32_t* next_vip) {
  if (!LoadState(loaded, next_vip)) {
    LogInfo("cannot start without valid relay state (%s and %s.bak)\n",
            g_state_path.c_str(), g_state_path.c_str());
    return false;
  }
  if (!SaveState(*next_vip)) {
    LogInfo("cannot start without writable relay state %s\n", g_state_path.c_str());
    return false;
  }
  return true;
}

std::string BansPath() { return g_dir + "relay_bans.txt"; }

std::string Ipv4NetToText(uint32_t net_ip) {
  const uint32_t h = ntohl(net_ip);
  char b[24];
  std::snprintf(b, sizeof(b), "%u.%u.%u.%u", (h >> 24) & 0xFF, (h >> 16) & 0xFF, (h >> 8) & 0xFF, h & 0xFF);
  return b;
}

// Seconds since 1970, for what has to outlast a restart.
int64_t WallSec() {
#ifdef LARECOMP_RELAY_TESTING
  return static_cast<int64_t>(std::time(nullptr)) + g_test_now_offset_ms.load(std::memory_order_relaxed) / 1000;
#else
  return static_cast<int64_t>(std::time(nullptr));
#endif
}

// A player the owner banned: the identity key, for good and at any address, and
// the address they had, which a new identity would come back from. Others may share
// that address or get it later, so its part ends. Without a proven identity there
// is only the address.
constexpr int64_t kBanAddressSec = 7 * 24 * 3600;
struct PlayerBan {
  uint32_t id = 0;  // for the panel, new at every start
  bool has_key = false;
  larecomp::friends::Id key{};
  uint32_t ip_net = 0;
  int64_t ip_until = 0;  // WallSec()
  std::string nick;

  int64_t AddressLeftMs() const { return std::max<int64_t>(0, ip_until - WallSec()) * 1000; }
  bool Over() const { return !has_key && !AddressLeftMs(); }
};

// "player <64 hex digits, or - for none> <ip> <end of the address part> <nick>"
bool ParsePlayerBan(const std::string& text, PlayerBan& out) {
  std::istringstream in(text);
  std::string word, key, ip;
  if (!(in >> word >> key >> ip >> out.ip_until) || word != "player") return false;
  out.has_key = key != "-";
  if (out.has_key && key.size() != out.key.size() * 2) return false;
  for (size_t i = 0; out.has_key && i < out.key.size(); ++i) {
    unsigned byte = 0;
    const char* at = key.data() + i * 2;
    const auto parsed = std::from_chars(at, at + 2, byte, 16);
    if (parsed.ec != std::errc() || parsed.ptr != at + 2) return false;
    out.key[i] = static_cast<uint8_t>(byte);
  }
  uint32_t host = 0;
  if (!larecomp::online::bind_detail::ParseDottedQuad(ip, &host)) return false;
  out.ip_net = htonl(host);
  std::getline(in >> std::ws, out.nick);
  return true;
}

// One IPv4 address or one player per line; blank lines, # comments and unreadable
// lines are ignored with a warning. Missing file = no bans yet.
bool LoadBansFile(const std::string& path, std::unordered_set<uint32_t>& banned,
                  std::vector<PlayerBan>* players = nullptr) {
  namespace bd = larecomp::online::bind_detail;
  banned.clear();
  if (players) players->clear();
  std::error_code ec;
  const bool exists = std::filesystem::exists(path, ec);
  if (ec) return false;
  if (!exists) return true;
  std::ifstream in(path);
  if (!in) return false;
  std::string line;
  size_t bad = 0;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::string text(bd::Trim(line));
    if (text.empty() || text[0] == '#') continue;
    uint32_t host = 0;
    PlayerBan player;
    if (bd::ParseDottedQuad(text, &host))
      banned.insert(htonl(host));
    else if (players && ParsePlayerBan(text, player))
      players->push_back(std::move(player));
    else
      ++bad;
  }
  if (in.bad()) return false;
  if (bad) LogInfo("WARNING relay bans file %s: %zu line(s) ignored\n", path.c_str(), bad);
  return true;
}

bool SaveBansFile(const std::string& path, const std::unordered_set<uint32_t>& banned,
                  const std::vector<PlayerBan>& players = {}) {
  std::vector<std::string> ips;
  ips.reserve(banned.size());
  for (uint32_t ip : banned) ips.push_back(Ipv4NetToText(ip));
  std::sort(ips.begin(), ips.end());
  std::string text;
  for (const auto& ip : ips) text += ip + "\n";
  for (const PlayerBan& p : players) {
    text += "player ";
    if (!p.has_key) text += "-";
    for (size_t i = 0; p.has_key && i < p.key.size(); ++i) {
      char hex[3];
      std::snprintf(hex, sizeof(hex), "%02x", p.key[i]);
      text += hex;
    }
    text += " " + Ipv4NetToText(p.ip_net) + " " + std::to_string(p.ip_until) + " " + p.nick + "\n";
  }
  return larecomp::online::DurableWrite(path, text);
}

// Peer-supplied strings (gamertag, session name) arrive straight off the wire,
// so treat them as hostile: they may be unterminated -- printf would overread
// past the field -- and may carry control characters or escape sequences aimed
// at whatever console reads the log. Copy into a bounded buffer, hard
// terminate, and replace anything non printable.
template <size_t N>
struct SafeStr {
  char text[N + 1];

  explicit SafeStr(const char (&raw)[N]) {
    size_t i = 0;
    for (; i < N; ++i) {
      unsigned char c = static_cast<unsigned char>(raw[i]);
      if (c == 0) break;
      text[i] = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '?';
    }
    text[i] = '\0';
    if (i == 0) {
      std::snprintf(text, sizeof(text), "<unnamed>");
    }
  }

  const char* c_str() const { return text; }
};

template <size_t N>
SafeStr<N> Safe(const char (&raw)[N]) {
  return SafeStr<N>(raw);
}

// ---------------------------------------------------------------------------
// Admin panel: web dashboard (read) + kick/ban (token-gated).
// The main relay thread OWNS the peer table. This HTTP server runs on its own
// thread and only touches three shared things under g_mtx: it READS the JSON
// snapshot the main loop publishes, and it PUSHES admin commands the main loop
// drains. It never touches the peer map directly, so the hot relay path stays
// lock-free.
// ---------------------------------------------------------------------------
// What a server line was queued for: players, and how many of them are in a session (the game shows
// chat only there).
struct SayResult {
  int players = 0;
  int in_sessions = 0;
};
constexpr int kKickMinutesDefault = 5;
constexpr int kKickMinutesMax = 7 * 24 * 60;

struct AdminCmd {
  int type;         // 0 = kick (drop + short cooldown), 1 = ban (block ip), 2 = unban, 3 = say
  uint32_t ip_net;  // target ip, network byte order
  std::string text;  // say: the line, already checked
  uint32_t room = 0;  // say: the room, or 0 for every room
  std::shared_ptr<std::promise<SayResult>> said;  // say: the answer for the panel
  // One player instead of an address: 4 = kick for `minutes`, 5 = ban, both of
  // the session `sid`; 6 = lift the kick or ban numbered `id`.
  uint64_t sid = 0;
  int minutes = 0;
  uint32_t id = 0;
};

// The line a drain sends. The players stay connected and are served until they leave.
constexpr const char* kRestartLine = "This server is going to restart. You can keep playing for now.";

// The same line to the same place within this long is a second press, not a second message.
constexpr int64_t kSayRepeatMs = 5000;
struct RecentSay {
  std::string text;
  uint32_t room;
  int64_t at_ms;
};

// A server line goes to this many players at a time, then waits this long.
constexpr int kSayBatch = 32;
constexpr int64_t kSayEveryMs = 20;
#ifdef LARECOMP_RELAY_TESTING
std::atomic<int64_t> g_test_say_every_ms{kSayEveryMs};
int64_t SayEveryMs() { return g_test_say_every_ms.load(); }
#else
int64_t SayEveryMs() { return kSayEveryMs; }
#endif

template <typename Remove>
void ApplyAdminCommand(const AdminCmd& cm, int64_t now, std::unordered_map<uint64_t, Peer>& peers,
                       std::unordered_set<uint32_t>& banned_ips, std::unordered_map<uint32_t, int64_t>& kick_until,
                       Remove&& remove_peer) {
  if (cm.type == 1) banned_ips.insert(cm.ip_net);
  if (cm.type == 2) {
    banned_ips.erase(cm.ip_net);
    kick_until.erase(cm.ip_net);
  }
  if (cm.type == 0) kick_until[cm.ip_net] = now + KickCooldownMs();
  if (cm.type == 0 || cm.type == 1) {
    char ip[64];
    IpToStr(cm.ip_net, ip, sizeof(ip));
    std::vector<uint64_t> doomed;
    for (const auto& kv : peers)
      if (kv.second.addr.sin_addr.s_addr == cm.ip_net) doomed.push_back(kv.first);
    for (uint64_t sid : doomed)
      remove_peer(sid, cm.type == 1 ? "banned by admin" : "kicked by admin");
    if (!doomed.empty()) LogAdminAction(cm.type == 1, ip);
  }
}

std::mutex g_mtx;
std::string g_json = "{\"list\":[]}";  // latest state snapshot (built by main loop)
std::vector<AdminCmd> g_cmds;          // pending admin actions (drained by main loop)
std::string g_token;                   // admin token; every request must carry ?key=
// The state snapshot is only built while somebody is asking for it. The HTTP
// thread stamps g_state_demand_ms on every /api/state request; the main loop
// builds a snapshot only if that stamp is under kSnapshotDemandMs old, and
// stamps g_json_built_ms (and wakes the waiters) when it publishes one.
constexpr int64_t kSnapshotDemandMs = 5000;
constexpr int64_t kSnapshotFreshMs = 1500;
std::atomic<int64_t> g_state_demand_ms{INT64_MIN / 2};
std::atomic<int64_t> g_json_built_ms{INT64_MIN / 2};
std::condition_variable g_json_cv;  // used with g_mtx

// ---------------------------------------------------------------------------
// Server identity, shown in the players' online pop-up (larecomp
// src/mc_engine/online/relay_info.cpp) and in the in-game server browser
// (src/mc_engine/online/server_browser). Set by the operator in server.toml
// next to the exe:
//
//   name = "My Relay"                  47 bytes at most
//   description = "Line one\nLine two" 255 bytes at most
//   region = "BR"                      23 bytes at most
//   tags = "Tokyo, drift"              comma-separated, 95 bytes at most
//   icon = "relay_icon.png"            square PNG, 64 KB and 512x512 at most
//   public_address = "x.ply.gg:1234"   where players reach this relay; empty =
//                                      the machine's own IP and the relay port
//   master = "master.example:31003"    the server list to appear on; empty = unlisted
//   mods_dir = "mods"                  folder in the exe's folder with one sub-folder
//                                      per mod (mods/<mod>/..., like the game's
//                                      models/<mod>/); served to players over HTTP
//   mods_required = "nissan_s15, tokyo" comma-separated, or "*" = every mod in
//                                      mods_dir; the other mods there are optional
//   public_http_port = 0               TCP port players reach the HTTP service
//                                      (mods) on, when a tunnel maps it elsewhere;
//                                      0 = the relay port + 1
//   identity_master_key = "<64 hex>"   check nicks: only a player who proves he
//                                      owns his gamertag on that master (its
//                                      /identity/v1/pubkey) gets in; empty = no check
//   identity_master = "host:port"      where players get that proof; empty = master
//   identity_names = "a.example:1234"  more names players reach this relay by
//                                      (comma-separated), besides public_address
//                                      and the machine's own IPs
//   identity_grace_sec = 20            seconds a new game session plays before its
//                                      gamertag must be proved (0..120; once per
//                                      session, 6 new sessions per IP a minute)
//   limit_peer_pps = 5000              relayed packets one player may send a
//                                      second, to anyone; 0 = no limit
//   limit_discovery_pps = 50           of those, LAN searches (broadcasts on port
//                                      1001, which go to every host)
//   limit_unanswered_pps = 1000        of those, packets to a player who has not
//                                      answered the sender
//   limit_ip_pps = 80000               relayed packets all the players behind one
//                                      address may send a second, together
//   limit_fanout_pps = 100000          broadcast copies the relay sends a second,
//                                      for all players together
//   search_routing = "all"             LAN search routing: "all" (every peer),
//                                      "shadow" (route as all, count what hosts
//                                      would miss in /status and the log), or
//                                      "hosts" (advertised hosts only)
//
// Strings are UTF-8; control characters are dropped. Without server.toml (or
// without a name in it) the older relay_name.txt / relay_icon.png still work.
// Everything is re-read every few seconds, so changes show up without a
// restart. The name can also be set from the panel API:
//   /api/name?key=<token>&name=<text>   (rewrites relay_name.txt; a name in
//                                        server.toml takes precedence)
//
// Asked for over this same UDP port with message types the online client
// never uses (20..27, v5 header), so it works through any tunnel the game
// traffic already uses. Every query must be as large as its answer (no
// amplification), and each source IP gets a small per-second budget.
constexpr uint8_t kInfoQueryType = 20;
constexpr uint8_t kInfoType = 21;
constexpr uint8_t kIconQueryType = 22;
constexpr uint8_t kIconChunkType = 23;
constexpr uint32_t kIconChunkBytes = 1024;
constexpr size_t kIconMaxBytes = 64 * 1024;
constexpr int kIdentityQueriesPerSec = 120;
// Answers to stateless queries (nick check, details, rooms, info, icon, version,
// hint) one second may hold, summed over every source address. The per-address
// limit above does not hold against forged source addresses. Reaching this cap
// also refuses real players and the master's probe, so it sits far above normal
// use and only keeps part of the thread free for relaying.
constexpr int kStatelessAnswersPerSec = 20000;

#pragma pack(push, 1)
// Must match larecomp relay_info.cpp.
struct InfoMsg {
  MsgHeader hdr;
  uint32_t token;
  uint16_t players;
  uint16_t sessions;
  uint32_t icon_size;
  uint32_t icon_crc;
  char name[48];
};
struct IconChunkMsg {
  MsgHeader hdr;
  uint32_t crc;
  uint32_t offset;
  uint32_t total;
  uint16_t len;
  uint8_t data[kIconChunkBytes];
};
#pragma pack(pop)

// The parts of server.toml besides the name and icon.
struct Identity {
  std::string description;
  std::string region;
  std::string tags;
  std::string public_host;   // empty = the announce's source IP
  uint16_t public_port = 0;  // 0 = the relay's own port
  std::string master_host;   // empty = do not announce
  uint16_t master_port = larecomp::browser::kMasterPort;
  std::string mods_dir = "mods";  // a plain folder name inside the exe's folder
  std::string mods_required;      // comma list as written; "*" = all
  uint16_t public_http_port = 0;  // 0 = the relay port + 1
  // Nick check (../protocol/identity_protocol.h). Off unless a key is set.
  bool id_enforce = false;
  uint8_t id_master_key[32] = {};
  std::string id_master_host;  // told to players in the challenge
  uint16_t id_master_port = 0;
  std::vector<std::string> id_names;  // CanonicalRelayName forms from the operator
  // How long a new ip+gamertag plays before it must be proved. The SDK's first
  // probe goes out before it knows the gamertag ("Player") and gives up after
  // ~3 s; the proof needs a round trip to the master first.
  int id_grace_sec = 20;
  // Relayed-packet budgets per sending peer, in packets per second; 0 = no limit.
  int limit_peer_pps = 5000;       // every relayed packet
  int limit_discovery_pps = 50;    // broadcasts on the discovery port (fan out to hosts)
  int limit_unanswered_pps = 1000;  // unicasts to a peer that has not answered the sender
  int limit_ip_pps = 80000;        // every relayed packet of all the peers behind one address
  int limit_fanout_pps = 100000;   // broadcast copies the relay sends, all peers together
  int max_peers_per_ip = 128;      // live peers one address may hold
  SearchRouting search_routing = SearchRouting::kAll;  // all, shadow or hosts
  int drain_max_sec = 4 * 3600;    // drain: exit after this long even with peers left
  uint32_t online_version_min = 2;
  uint32_t online_version_max = 0xFFFFFFFFu;
  // Friends shared with another relay (relay_link.h). Off without a key. With a hub address this relay is the
  // spoke, without one the hub.
  bool link_on = false;
  larecomp::relay_link::Key link_key{};
  uint32_t link_hub_ip = 0;  // network order, 0 = this relay is the hub
  uint16_t link_hub_port = 0;
  uint32_t link_from_ip = 0;  // the hub takes link packets from this address only, 0 = any
};

uint16_t g_relay_port = 0;  // the UDP port bound (set before the first LoadIdentity)
std::mutex g_ident_mtx;  // guards the four below (HTTP thread writes the name)
std::string g_server_name;
Identity g_ident;
std::vector<uint8_t> g_icon;
uint32_t g_icon_crc = 0;
// Random per run and sent to the master alone: the master lists this relay
// only if the details it reads back from the announced address carry a proof
// made with it (browser::ListingProof).
uint8_t g_secret[16] = {};

// Wakes the mods thread before its next 5 s pass when LoadIdentity sees
// mods_dir or mods_required change.
std::mutex g_mods_wake_mtx;
std::condition_variable g_mods_wake;
bool g_mods_dirty = false;

uint32_t Crc32(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return ~c;
}

// Valid UTF-8 without control characters (newlines kept only when asked),
// trimmed, at most max_bytes and never cut inside a character: the text ends
// up on other people's screens.
std::string CleanText(const std::string& in, size_t max_bytes, bool keep_newlines) {
  std::string out;
  const auto* p = reinterpret_cast<const unsigned char*>(in.data());
  const size_t n = in.size();
  for (size_t i = 0; i < n;) {
    const unsigned char c = p[i];
    const size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    bool ok = len != 0 && i + len <= n;
    for (size_t k = 1; ok && k < len; ++k) ok = (p[i + k] & 0xC0) == 0x80;
    if (ok && len == 2) ok = c >= 0xC2;  // overlong
    if (ok && len == 3)
      ok = !(c == 0xE0 && p[i + 1] < 0xA0) &&  // overlong
           !(c == 0xED && p[i + 1] >= 0xA0);   // surrogates
    if (ok && len == 4)
      ok = c <= 0xF4 && !(c == 0xF0 && p[i + 1] < 0x90) && !(c == 0xF4 && p[i + 1] >= 0x90);
    if (!ok) {
      ++i;
      continue;
    }
    if (len == 1) {
      if (c == '\r' || c == '\t') {
        if (out.size() + 1 > max_bytes) break;
        out += ' ';
        ++i;
        continue;
      }
      if (c == '\n' && !keep_newlines) break;
      if ((c < 0x20 && c != '\n') || c == 0x7F) {
        ++i;
        continue;
      }
    }
    if (out.size() + len > max_bytes) break;
    out.append(in, i, len);
    i += len;
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
  const size_t b = out.find_first_not_of(" \n");
  return b == std::string::npos ? std::string() : out.substr(b);
}

std::string CleanName(const std::string& in) { return CleanText(in, 47, false); }

// "host" or "host:port"; keeps `port` when none is given or it is invalid.
void SplitHostPort(const std::string& in, std::string& host, uint16_t& port) {
  host = in;
  const size_t colon = in.rfind(':');
  if (colon == std::string::npos) return;
  const int p = std::atoi(in.c_str() + colon + 1);
  host.resize(colon);
  if (p > 0 && p < 65536) port = static_cast<uint16_t>(p);
}

struct TomlFile {
  bool found = false;
  bool ok = true;
  bool clean = true;
  std::string error;
  uint64_t size = 0;
  int64_t mtime = 0;
  uint64_t hash = 0;
  std::unordered_map<std::string, std::string> kv;
};

std::string TrimAscii(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  return s.substr(b, e - b);
}

// The subset of TOML server.toml needs, with the same tolerance the relay has
// always had: one `key = value` per line, quoted (with \" \\ \n \t escapes) or
// bare values, # comments, `[section]` and empty lines ignored, duplicate keys
// last-one-wins. `clean` records a line cut inside a quoted value so a reload
// can wait instead of applying a half-written string.
TomlFile ReadTomlFile(const std::string& path) {
  TomlFile out;
  std::error_code ec;
  const bool exists = std::filesystem::exists(path, ec);
  if (ec) {
    out.found = true;
    out.ok = false;
    out.error = "cannot check server.toml: " + ec.message();
    return out;
  }
  if (!exists) {
    out.found = false;
    return out;
  }
  out.found = true;
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    out.ok = false;
    out.error = "cannot read server.toml";
    return out;
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad()) {
    out.ok = false;
    out.error = "cannot read server.toml";
    return out;
  }
  out.size = text.size();
  {
    larecomp::browser::Fnv1a64 h;
    if (!text.empty()) h.Add(text.data(), text.size());
    out.hash = h.h;
    std::error_code tec;
    const auto wt = std::filesystem::last_write_time(path, tec);
    if (!tec) out.mtime = wt.time_since_epoch().count();
  }
  size_t pos = 0;
  size_t line_no = 0;
  bool first = true;
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    pos = nl == std::string::npos ? text.size() : nl + 1;
    ++line_no;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (first && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
        static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF)
      line.erase(0, 3);  // BOM (Notepad)
    first = false;
    const size_t start = line.find_first_not_of(" \t");
    if (start == std::string::npos || line[start] == '#') continue;
    if (line[start] == '[') continue;  // [section] line
    const size_t eq = line.find('=');
    if (eq == std::string::npos || start >= eq) continue;
    const std::string key = TrimAscii(line.substr(start, eq - start));
    if (key.empty()) continue;
    const size_t v = line.find_first_not_of(" \t", eq + 1);
    if (v == std::string::npos) continue;  // `key =` with no value: ignored, as before
    std::string value;
    if (line[v] == '"') {
      bool closed = false;
      size_t i = v + 1;
      for (; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '\\') {
          if (i + 1 < line.size()) {
            const char e = line[++i];
            value += e == 'n' ? '\n' : e == 't' ? '\t' : e;
          } else {
            value += '\\';
          }
        } else if (ch == '"') {
          closed = true;
          ++i;
          break;
        } else {
          value += ch;
        }
      }
      if (!closed) {
        out.clean = false;
        if (out.error.empty())
          out.error = "line " + std::to_string(line_no) + ": unterminated string for " + key;
      }
      // Text after a closing quote was ignored by the old reader too.
    } else {
      const size_t end = line.find_first_of("#\r\n", v);
      value = line.substr(v, end == std::string::npos ? std::string::npos : end - v);
      while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
    }
    out.kv[key] = value;
  }
  return out;
}

// A PNG with its IHDR inside the size limits, or nothing.
bool IconLooksValid(const std::vector<uint8_t>& d) {
  static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  if (d.size() < 33 || d.size() > kIconMaxBytes || std::memcmp(d.data(), kSig, 8) != 0)
    return false;
  if (std::memcmp(d.data() + 12, "IHDR", 4) != 0) return false;
  auto be32 = [&](size_t o) {
    return (uint32_t(d[o]) << 24) | (uint32_t(d[o + 1]) << 16) | (uint32_t(d[o + 2]) << 8) |
           uint32_t(d[o + 3]);
  };
  const uint32_t w = be32(16), h = be32(20);
  return w > 0 && h > 0 && w <= 512 && h <= 512;
}

enum class ConfigStatus { kApplied, kDeferred, kError };

ConfigStatus LoadConfig(bool log) {
  std::lock_guard<std::mutex> cfg_lock(g_config_mtx);
  const bool starting = !g_have_applied_config;
  const TomlFile tf = ReadTomlFile(g_dir + "server.toml");
  const ReloadSignature sig{tf.found, tf.size, tf.mtime, tf.hash};
  auto same_sig = [](const ReloadSignature& a, const ReloadSignature& b) {
    return a.found == b.found && a.size == b.size && a.mtime == b.mtime && a.hash == b.hash;
  };
  std::string error;
  if (!tf.ok) error = tf.error;
  if (!tf.found && g_toml_configured) error = "server.toml is missing";
  if (error.empty() && tf.found && !starting) {
    if (!g_have_last_seen_sig || !same_sig(sig, g_last_seen_sig)) {
      g_last_seen_sig = sig;
      g_have_last_seen_sig = true;
      return ConfigStatus::kDeferred;  // wait for the file to stop changing before applying it
    }
    if (!tf.clean) error = tf.error.empty() ? "unterminated string" : tf.error;
  }
  const auto& toml = tf.kv;
  auto get = [&](const char* k) {
    auto it = toml.find(k);
    return it == toml.end() ? std::string() : it->second;
  };
  auto has = [&](const char* k) { return toml.find(k) != toml.end(); };
  const bool warn_for_sig = log || !g_have_warned_sig || !same_sig(sig, g_last_warned_sig);
  bool warned = false;
  auto warn = [&](const std::string& msg) {
    if (!warn_for_sig) return;
    LogInfo("WARNING server.toml: %s\n", msg.c_str());
    warned = true;
  };
  auto mark_warned = [&] {
    if (warned && warn_for_sig) {
      g_last_warned_sig = sig;
      g_have_warned_sig = true;
    }
  };
  auto atoi_clamp = [](const std::string& v, long lo, long hi) -> long {
    const long raw = std::strtol(v.c_str(), nullptr, 10);
    if (raw < lo) return lo;
    if (raw > hi) return hi;
    return raw;
  };
  auto read_name_file = [&]() {
    std::string result;
    if (FILE* f = std::fopen((g_dir + "relay_name.txt").c_str(), "rb")) {
      char line[256] = {};
      if (std::fgets(line, sizeof(line), f)) result = CleanName(line);
      std::fclose(f);
    }
    return result;
  };

  Identity id;
  std::string name;
  bool log_full_addresses = false;
  long http_per_ip = 16;
  std::string icon_file = "relay_icon.png";
  std::string identity_names_raw;
  uint32_t parsed_vip_first = g_vip_first, parsed_vip_last = g_vip_last;
  bool was_enforced = false;
  if (!starting) {
    {
      std::lock_guard<std::mutex> lk(g_ident_mtx);
      id = g_ident;
      name = g_server_name;
      was_enforced = g_ident.id_enforce;
    }
    log_full_addresses = g_log_full_addresses.load();
    http_per_ip = static_cast<long>(g_http_per_ip);
    icon_file = g_icon_file;
    identity_names_raw = g_identity_names_raw;
  }

  if (error.empty() && tf.found) {
    // Online version range: absent keys use the defaults. A bad value or
    // min > max is a config error (last good stays on reload, startup refuses).
    id.online_version_min = Identity{}.online_version_min;
    id.online_version_max = 0xFFFFFFFFu;
    auto version_key = [&](const char* key, uint32_t* out) {
      const std::string text = TrimAscii(get(key));
      if (text.empty()) return false;
      char* end = nullptr;
      errno = 0;
      const unsigned long long n = std::strtoull(text.c_str(), &end, 10);
      if (errno != 0 || !end || end == text.c_str() || *end != '\0' || n > 0xFFFFFFFFull) return false;
      *out = static_cast<uint32_t>(n);
      return true;
    };
    if (has("online_version_min") && !version_key("online_version_min", &id.online_version_min))
      error = "online_version_min must be a whole number 0..4294967295";
    if (error.empty() && has("online_version_max") && !version_key("online_version_max", &id.online_version_max))
      error = "online_version_max must be a whole number 0..4294967295";
    // An older file may set only a maximum below the current default.
    if (!has("online_version_min") && id.online_version_min > id.online_version_max)
      id.online_version_min = id.online_version_max;
    if (error.empty() && id.online_version_min > id.online_version_max)
      error = "online_version_min must be at most online_version_max";
    if (has("log_full_addresses")) log_full_addresses = get("log_full_addresses") == "true";
    if (has("http_per_ip")) {
      const std::string cap = get("http_per_ip");
      char* end = nullptr;
      const long n = std::strtol(cap.c_str(), &end, 10);
      if (!cap.empty() && end && !*end && n >= 1 && n <= 32) {
        http_per_ip = n;
      } else {
        http_per_ip = 16;
        warn("invalid http_per_ip (use 1 to 32); using 16");
      }
    }
    if (has("vip_range")) {
      uint32_t first = 0, last = 0;
      if (!ParseVipRange(get("vip_range"), &first, &last))
        error = "vip_range must be two addresses in 10.0.0.0/8, first before last";
      else if (!starting && (first != g_vip_first || last != g_vip_last))
        error = "vip_range cannot change while running (restart to change it)";
      else {
        parsed_vip_first = first;
        parsed_vip_last = last;
      }
    }
    if (error.empty() && has("public_http_port")) {
      const std::string v = get("public_http_port");
      const long p = std::strtol(v.c_str(), nullptr, 10);
      if (p > 0 && p < 65536) {
        id.public_http_port = static_cast<uint16_t>(p);
      } else {
        id.public_http_port = 0;
        if (!v.empty() && (p <= 0 || p >= 65536)) warn("public_http_port outside 0..65535; using 0");
      }
    }
    if (error.empty() && has("identity_master_key")) {
      namespace ident = larecomp::identity;
      const std::string key_text = CleanText(get("identity_master_key"), 128, false);
      if (key_text.empty()) {
        id.id_enforce = false;
        std::memset(id.id_master_key, 0, sizeof(id.id_master_key));
      } else if (key_text.size() != 64 || !ident::FromHex(key_text, id.id_master_key, 32)) {
        error = "identity_master_key must be 64 hex digits (or empty)";
      } else {
        id.id_enforce = true;
      }
    } else if (error.empty() && !has("identity_master_key") && !starting && id.id_enforce) {
      warn("identity_master_key omitted; keeping the previous key");
    }
    if (error.empty() && has("identity_grace_sec")) {
      const std::string v = get("identity_grace_sec");
      if (!v.empty()) {
        const long raw = std::strtol(v.c_str(), nullptr, 10);
        const long clamped = atoi_clamp(v, 0, 120);
        if (raw < 0 || raw > 120) warn("identity_grace_sec clamped to 0..120");
        id.id_grace_sec = static_cast<int>(clamped);
      }
    }
    auto limit_key = [&](const char* key, int& out) {
      if (!has(key)) return;
      const std::string v = get(key);
      if (v.empty()) return;
      const long raw = std::strtol(v.c_str(), nullptr, 10);
      if (raw < 0 || raw > 10000000) warn(std::string(key) + " clamped to 0..10000000");
      out = static_cast<int>(atoi_clamp(v, 0, 10000000));
    };
    limit_key("limit_peer_pps", id.limit_peer_pps);
    limit_key("limit_discovery_pps", id.limit_discovery_pps);
    limit_key("limit_unanswered_pps", id.limit_unanswered_pps);
    limit_key("limit_ip_pps", id.limit_ip_pps);
    limit_key("limit_fanout_pps", id.limit_fanout_pps);
    if (has("search_routing")) {
      const std::string v = TrimAscii(get("search_routing"));
      if (v == "all")
        id.search_routing = SearchRouting::kAll;
      else if (v == "shadow")
        id.search_routing = SearchRouting::kShadow;
      else if (v == "hosts")
        id.search_routing = SearchRouting::kHosts;
      else
        warn("search_routing must be all, shadow or hosts; keeping the previous value");
    } else {
      // Unlike the other keys, an omitted switch returns to its safe default
      // on reload so commenting out or deleting the line is a live rollback.
      id.search_routing = SearchRouting::kAll;
    }
    if (has("max_peers_per_ip")) {
      const std::string v = get("max_peers_per_ip");
      const std::string text = TrimAscii(v);
      char* end = nullptr;
      const long raw = text.empty() ? 0 : std::strtol(text.c_str(), &end, 10);
      const bool numeric = !text.empty() && end && end != text.c_str() && *end == '\0';
      if (!numeric) {
        warn("max_peers_per_ip is not a number; keeping the previous value");
      } else {
        if (raw < 1 || raw > 4096) warn("max_peers_per_ip clamped to 1..4096");
        id.max_peers_per_ip = static_cast<int>((std::max)(1L, (std::min)(4096L, raw)));
      }
    }
    if (has("drain_max_sec")) {
      const std::string v = get("drain_max_sec");
      const long raw = std::strtol(v.c_str(), nullptr, 10);
      if (raw <= 0) {
        id.drain_max_sec = 4 * 3600;
        if (!v.empty()) warn("drain_max_sec must be positive; using 14400");
      } else if (raw > 31536000) {
        id.drain_max_sec = 31536000;
        warn("drain_max_sec clamped to 31536000");
      } else {
        id.drain_max_sec = static_cast<int>(raw);
      }
    }
    if (has("description")) id.description = CleanText(get("description"), 255, true);
    if (has("region")) id.region = CleanText(get("region"), 23, false);
    if (has("tags")) id.tags = CleanText(get("tags"), 95, false);
    if (has("public_address")) {
      std::string host;
      uint16_t port = 0;
      SplitHostPort(CleanText(get("public_address"), 127, false), host, port);
      if (host.size() > 63) host.clear();  // does not fit the announce
      id.public_host = host;
      id.public_port = port;
    }
    if (has("master")) {
      std::string host;
      uint16_t port = larecomp::browser::kMasterPort;
      SplitHostPort(CleanText(get("master"), 127, false), host, port);
      id.master_host = host;
      id.master_port = port;
    }
    // Relative to the data directory (next to the exe by default), or an
    // absolute path to a shared mods folder. Only manifest-listed files are
    // ever served, whatever the folder is.
    if (has("mods_dir")) {
      id.mods_dir = CleanText(get("mods_dir"), 1023, false);
      if (id.mods_dir.empty()) id.mods_dir = "mods";
    }
    if (has("mods_required")) id.mods_required = CleanText(get("mods_required"), 1023, false);
    if (has("identity_master")) {
      std::string host;
      uint16_t port = larecomp::browser::kMasterPort;
      SplitHostPort(CleanText(get("identity_master"), 127, false), host, port);
      if (host.empty()) {
        host = id.master_host;
        port = id.master_port;
      }
      if (host.size() > 63) host.clear();
      id.id_master_host = host;
      id.id_master_port = port;
    } else if (starting || has("master")) {
      id.id_master_host = id.master_host;
      id.id_master_port = id.master_port;
      if (id.id_master_host.size() > 63) id.id_master_host.clear();
    }
    if (has("identity_names")) identity_names_raw = CleanText(get("identity_names"), 1023, false);
    if (starting || has("identity_names") || has("public_address")) {
      namespace ident = larecomp::identity;
      id.id_names.clear();
      for (size_t pos = 0; pos <= identity_names_raw.size();) {
        size_t comma = identity_names_raw.find(',', pos);
        if (comma == std::string::npos) comma = identity_names_raw.size();
        std::string one = identity_names_raw.substr(pos, comma - pos);
        while (!one.empty() && one.front() == ' ') one.erase(one.begin());
        if (!one.empty()) {
          std::string host;
          uint16_t p = g_relay_port;
          SplitHostPort(one, host, p);
          id.id_names.push_back(ident::CanonicalRelayName(host, p));
        }
        pos = comma + 1;
      }
      if (!id.public_host.empty())
        id.id_names.push_back(ident::CanonicalRelayName(
            id.public_host, id.public_port ? id.public_port : g_relay_port));
    }
    // The link: each key that is omitted goes back to off, so deleting a line takes the link down.
    id.link_on = false;
    id.link_key = {};
    id.link_hub_ip = 0;
    id.link_hub_port = 0;
    id.link_from_ip = 0;
    if (has("link_key_file") && !TrimAscii(get("link_key_file")).empty()) {
      std::ifstream key_file(g_dir + TrimAscii(get("link_key_file")));
      std::string text;
      std::getline(key_file, text);
      id.link_on = larecomp::identity::FromHex(TrimAscii(text), id.link_key.data(), id.link_key.size());
      if (!id.link_on) warn("link_key_file must hold 64 hex digits; the link is off");
      // A number, not a name: the relay must never wait on a look-up.
      auto number = [](const std::string& dotted, uint32_t& out) {
        in_addr a{};
        if (inet_pton(AF_INET, dotted.c_str(), &a) != 1) return false;
        out = a.s_addr;
        return true;
      };
      const std::string hub = has("link_hub") ? TrimAscii(get("link_hub")) : std::string();
      if (id.link_on && !hub.empty()) {
        std::string host;
        uint16_t port = 0;
        SplitHostPort(hub, host, port);
        if (port == 0 || !number(host, id.link_hub_ip)) {
          warn("link_hub must be a.b.c.d:port; the link is off");
          id.link_on = false;
        } else {
          id.link_hub_port = port;
        }
      }
      const std::string from = has("link_from") ? TrimAscii(get("link_from")) : std::string();
      if (id.link_on && !from.empty() && !number(from, id.link_from_ip)) {
        warn("link_from must be a.b.c.d; the link is off");
        id.link_on = false;
      }
    }
    if (has("icon")) {
      const std::string configured = get("icon");
      if (!configured.empty() && configured.find_first_of("/\\:") == std::string::npos &&
          configured.find("..") == std::string::npos)
        icon_file = configured;
      else
        icon_file = "relay_icon.png";
    }
  }

  std::vector<uint8_t> icon;
  uint32_t crc = 0;
  bool icon_rejected = false;
  if (error.empty()) {
    if (has("name")) {
      name = CleanName(get("name"));
      if (name.empty()) name = read_name_file();
    } else if (starting) {
      name = read_name_file();
    } else {
      const std::string from_file = read_name_file();
      if (!from_file.empty()) name = from_file;
    }
    if (FILE* f = std::fopen((g_dir + icon_file).c_str(), "rb")) {
      uint8_t buf[4096];
      size_t got;
      do {
        got = std::fread(buf, 1, sizeof(buf), f);
        icon.insert(icon.end(), buf, buf + got);
      } while (got == sizeof(buf) && icon.size() <= kIconMaxBytes);
      const bool read_error = std::ferror(f) != 0;
      std::fclose(f);
      if (read_error || !IconLooksValid(icon)) {
        icon_rejected = read_error || !icon.empty();
        icon.clear();
      }
    }
    crc = icon.empty() ? 0 : Crc32(icon.data(), icon.size());
  }

  if (!error.empty()) {
    mark_warned();
    if (log || error != g_last_config_error) {
      if (log && !g_have_applied_config)
        LogInfo("ERROR server.toml: %s; refusing to start\n", error.c_str());
      else
        LogInfo("ERROR server.toml: %s%s\n", error.c_str(),
                g_have_applied_config ? " (keeping last good settings)" : "");
      g_last_config_error = error;
    }
    return ConfigStatus::kError;
  }
  g_last_config_error.clear();

  std::lock_guard<std::mutex> lk(g_ident_mtx);
  const bool changed =
      name != g_server_name || crc != g_icon_crc || id.description != g_ident.description ||
      id.region != g_ident.region || id.tags != g_ident.tags || id.public_host != g_ident.public_host ||
      id.public_port != g_ident.public_port || id.master_host != g_ident.master_host ||
      id.master_port != g_ident.master_port || id.mods_dir != g_ident.mods_dir ||
      id.mods_required != g_ident.mods_required || id.public_http_port != g_ident.public_http_port ||
      id.id_enforce != g_ident.id_enforce ||
      std::memcmp(id.id_master_key, g_ident.id_master_key, 32) != 0 ||
      id.id_master_host != g_ident.id_master_host || id.id_master_port != g_ident.id_master_port ||
      id.id_names != g_ident.id_names || id.id_grace_sec != g_ident.id_grace_sec ||
      id.link_on != g_ident.link_on || id.link_key != g_ident.link_key || id.link_hub_ip != g_ident.link_hub_ip ||
      id.link_hub_port != g_ident.link_hub_port || id.link_from_ip != g_ident.link_from_ip ||
      id.limit_peer_pps != g_ident.limit_peer_pps ||
      id.limit_discovery_pps != g_ident.limit_discovery_pps ||
      id.limit_unanswered_pps != g_ident.limit_unanswered_pps ||
      id.limit_ip_pps != g_ident.limit_ip_pps || id.limit_fanout_pps != g_ident.limit_fanout_pps ||
      id.search_routing != g_ident.search_routing ||
      id.max_peers_per_ip != g_ident.max_peers_per_ip ||
      id.drain_max_sec != g_ident.drain_max_sec ||
      id.online_version_min != g_ident.online_version_min ||
      id.online_version_max != g_ident.online_version_max || icon_file != g_icon_file ||
      log_full_addresses != g_log_full_addresses.load() ||
      static_cast<size_t>(http_per_ip) != g_http_per_ip;
  const bool mods_changed =
      id.mods_dir != g_ident.mods_dir || id.mods_required != g_ident.mods_required;
  if (mods_changed) {
    std::lock_guard<std::mutex> wk(g_mods_wake_mtx);
    g_mods_dirty = true;
    g_mods_wake.notify_one();
  }
  g_log_full_addresses.store(log_full_addresses);
  g_http_per_ip = static_cast<size_t>(http_per_ip);
  if (starting) {
    g_vip_first = parsed_vip_first;
    g_vip_last = parsed_vip_last;
  }
  g_server_name = name;
  g_ident = id;
  g_icon = std::move(icon);
  g_icon_crc = crc;
  g_icon_file = icon_file;
  g_identity_names_raw = identity_names_raw;
  g_have_applied_config = true;
  g_last_seen_sig = sig;
  g_have_last_seen_sig = true;
  mark_warned();
  if (tf.found && tf.ok) g_toml_configured = true;
  if (log || changed) {
    const std::string icon_text =
        g_icon.empty() ? (icon_rejected ? icon_file + " REJECTED (PNG, <=64 KB, <=512x512)"
                                        : "(none; " + icon_file + ")")
                       : std::to_string(g_icon.size()) + " bytes";
    const std::string listing =
        g_ident.master_host.empty()
            ? std::string("unlisted (no master in server.toml)")
            : "listed on " + g_ident.master_host + ":" + std::to_string(g_ident.master_port);
    LogInfo("server name: %s | icon: %s\n",
            g_server_name.empty() ? "(none; server.toml)" : g_server_name.c_str(), icon_text.c_str());
    LogInfo("server browser: region \"%s\" | tags \"%s\" | %zu-byte description | %s%s\n",
            g_ident.region.c_str(), g_ident.tags.c_str(), g_ident.description.size(),
            listing.c_str(), tf.found ? "" : " | server.toml not found");
    if (g_ident.online_version_min == 0 && g_ident.online_version_max == 0xFFFFFFFFu)
      LogInfo("online version range: any\n");
    else
      LogInfo("online version range: %u..%u\n", g_ident.online_version_min,
              g_ident.online_version_max);
    if (g_ident.id_enforce) {
      std::string names;
      for (const auto& n : g_ident.id_names)
        names += (names.empty() ? "" : ", ") + n;
      LogInfo("nick check: ON (master key %s, proofs from %s) | names: %s + this machine's IPs\n",
              larecomp::identity::Fingerprint(g_ident.id_master_key).c_str(),
              g_ident.id_master_host.empty() ? "(none!)" :
                  (g_ident.id_master_host + ":" + std::to_string(g_ident.id_master_port)).c_str(),
              names.empty() ? "(none)" : names.c_str());
    } else if (was_enforced && !log) {
      LogInfo("WARNING nick check: OFF (identity_master_key is empty in server.toml)\n");
    } else {
      LogInfo("nick check: off (no identity_master_key in server.toml)\n");
    }
  }
  return ConfigStatus::kApplied;
}

bool LoadIdentity(bool log) { return LoadConfig(log) != ConfigStatus::kError; }

bool SaveName(const std::string& raw) {
  static std::mutex save_mutex;
  std::lock_guard<std::mutex> save_lock(save_mutex);
  if (LoadConfig(false) != ConfigStatus::kApplied) return false;
  const std::string name = CleanName(raw);
  FILE* f = std::fopen((g_dir + "relay_name.txt").c_str(), "wb");
  if (!f) return false;
  std::fprintf(f, "%s\n", name.c_str());
  std::fclose(f);
  return LoadConfig(false) == ConfigStatus::kApplied;
}

// %XX and '+' decoding for the name parameter. In a URL path '+' is a plain
// character (a mod file may be named "a+b.bin"), so paths pass plus_is_space
// false.
std::string UrlDecode(const std::string& s, bool plus_is_space = true) {
  std::string o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '+' && plus_is_space) {
      o += ' ';
    } else if (s[i] == '%' && i + 2 < s.size()) {
      o += static_cast<char>(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
      i += 2;
    } else {
      o += s[i];
    }
  }
  return o;
}

// ---------------------------------------------------------------------------
// Mods the relay plays with (mods_dir next to the exe, one sub-folder per
// mod), described by a manifest and served over HTTP so players can fetch
// what they miss (browser_protocol.h has the format). Only files listed in
// the manifest are ever served: the HTTP side looks names up in the map built
// here and never opens a path it was sent.
//
// A dedicated thread rebuilds the manifest every 5 s (sooner when server.toml
// changes the mods keys) and publishes it as an immutable snapshot under
// g_mods_mtx. Hashing a big mod takes seconds, so neither the relay loop nor
// the HTTP accept loop ever waits for it; files whose size and write time did
// not change keep their hash from the previous pass.
// ---------------------------------------------------------------------------
namespace fs = std::filesystem;

constexpr size_t kModsMax = 64;
constexpr size_t kModFilesMax = 20000;
constexpr uint64_t kModBytesMax = 4ull << 30;
constexpr size_t kModHashChunk = 1 << 20;
constexpr int kDownloadsMax = 16;  // concurrent /mods/file threads
constexpr int kDownloadsPerIp = 3;
constexpr size_t kDownloadChunk = 256 * 1024;

struct ModFile {
  fs::path abs;
  uint64_t size = 0;
};

struct ModsState {
  std::string manifest;                            // empty = no mods
  std::unordered_map<std::string, ModFile> files;  // "<mod>/<relative path>"
  int required = 0, optional = 0;
  size_t file_count = 0;
  uint64_t bytes = 0;
  uint32_t crc = 0;  // Crc32 of the manifest; 0 = no mods
};

std::mutex g_mods_mtx;  // guards the pointer; a published state never changes
std::shared_ptr<const ModsState> g_mods = std::make_shared<const ModsState>();
std::atomic<bool> g_http_bound{false};  // the HTTP service is listening
std::atomic<int> g_downloads{0};        // /mods/file threads running
std::mutex g_download_mtx;
std::unordered_map<uint32_t, int> g_downloads_by_ip;

bool StartDownload(uint32_t ip) {
  std::lock_guard<std::mutex> lock(g_download_mtx);
  const auto it = g_downloads_by_ip.find(ip);
  if (g_downloads.load() >= kDownloadsMax ||
      (it != g_downloads_by_ip.end() && it->second >= kDownloadsPerIp)) return false;
  ++g_downloads_by_ip[ip];
  ++g_downloads;
  return true;
}

void FinishDownload(uint32_t ip) {
  std::lock_guard<std::mutex> lock(g_download_mtx);
  auto it = g_downloads_by_ip.find(ip);
  if (--it->second == 0) g_downloads_by_ip.erase(it);
  --g_downloads;
}

std::shared_ptr<const ModsState> ModsSnapshot() {
  std::lock_guard<std::mutex> lk(g_mods_mtx);
  return g_mods;
}

// UTF-8 <-> path, the same under C++17 (standalone build) and C++20+ (CMake),
// where u8string became std::u8string.
fs::path PathFromUtf8(const std::string& s) {
#if defined(__cpp_char8_t)
  return fs::path(std::u8string(s.begin(), s.end()));
#else
  return fs::u8path(s);
#endif
}

std::string Utf8Of(const fs::path& p) {
  const auto s = p.generic_u8string();
  return std::string(s.begin(), s.end());
}

bool ModNameOk(const std::string& n) {
  if (n.empty() || n[0] == '.') return false;
  for (const char c : n)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
          c == '.' || c == '-'))
      return false;
  return true;
}

// Programs and scripts are never handed to players, whatever the operator
// dropped in the folder.
bool BlockedModExtension(const fs::path& p) {
  std::string e = Utf8Of(p.extension());
  for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  static const char* const kBlocked[] = {".exe", ".dll", ".bat", ".cmd", ".com", ".ps1", ".vbs",
                                         ".js",  ".msi", ".scr", ".lnk", ".sh"};
  for (const char* b : kBlocked)
    if (e == b) return true;
  return false;
}

bool HashModFile(const fs::path& p, uint64_t* out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  std::vector<char> buf(kModHashChunk);
  larecomp::browser::Fnv1a64 h;
  while (f) {
    if (g_shutting_down.load()) return false;
    f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const std::streamsize got = f.gcount();
    if (got > 0) h.Add(buf.data(), static_cast<size_t>(got));
  }
  if (f.bad()) return false;
  *out = h.h;
  return true;
}

struct ModHashEntry {
  uint64_t size = 0;
  int64_t mtime = 0;
  uint64_t hash = 0;
  bool seen = false;
};
using ModHashCache = std::map<fs::path, ModHashEntry>;

std::string HumanBytes(uint64_t b) {
  char s[32];
  if (b >= (1ull << 20))
    std::snprintf(s, sizeof(s), "%llu MB", static_cast<unsigned long long>((b + (1ull << 19)) >> 20));
  else
    std::snprintf(s, sizeof(s), "%llu KB", static_cast<unsigned long long>((b + 1023) >> 10));
  return s;
}

// Scans root and builds the manifest. Anything worth telling the operator
// goes to `notes` (logged by the caller only when they change, so a bad file
// does not repeat in the log every 5 s).
std::shared_ptr<ModsState> BuildMods(const fs::path& root, const std::string& required_list,
                                     ModHashCache& cache, std::vector<std::string>& notes) {
  auto st = std::make_shared<ModsState>();
  const std::string root_name = Utf8Of(root.filename());

  // "*" = all; otherwise names, comma-separated.
  bool all_required = false;
  std::unordered_set<std::string> required;
  {
    size_t i = 0;
    while (i <= required_list.size()) {
      size_t comma = required_list.find(',', i);
      if (comma == std::string::npos) comma = required_list.size();
      std::string n = required_list.substr(i, comma - i);
      const size_t b = n.find_first_not_of(" \t");
      const size_t e = n.find_last_not_of(" \t");
      n = b == std::string::npos ? std::string() : n.substr(b, e - b + 1);
      if (n == "*")
        all_required = true;
      else if (!n.empty())
        required.insert(n);
      i = comma + 1;
    }
  }

  std::error_code ec;
  if (!fs::is_directory(root, ec)) {
    for (const auto& n : required)
      notes.push_back("required mod \"" + n + "\" listed, but " + root_name + "/ does not exist");
    cache.clear();
    return st;
  }

  std::vector<std::string> mods;
  for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (it->is_symlink(e2) || !it->is_directory(e2)) continue;
    const std::string n = Utf8Of(it->path().filename());
    if (n.empty() || n[0] == '.') continue;
    if (!ModNameOk(n)) {
      notes.push_back("skipped folder \"" + n + "\": a mod name is letters, digits, _ . - only");
      continue;
    }
    mods.push_back(n);
  }
  std::sort(mods.begin(), mods.end());

  struct Found {
    std::string rel;
    fs::path abs;
    uint64_t size;
    int64_t mtime;
  };
  std::unordered_set<std::string> included;
  for (size_t m = 0; m < mods.size(); ++m) {
    const std::string& mod = mods[m];
    if (included.size() >= kModsMax) {
      notes.push_back("more than " + std::to_string(kModsMax) + " mods: skipped \"" + mod +
                      "\" and the rest");
      break;
    }
    const fs::path mod_root = root / PathFromUtf8(mod);
    std::vector<Found> found;
    uint64_t mod_bytes = 0;
    std::error_code wec;
    fs::recursive_directory_iterator it(mod_root, fs::directory_options::skip_permission_denied, wec);
    for (const fs::recursive_directory_iterator end; !wec && it != end; it.increment(wec)) {
      std::error_code e2;
      const fs::directory_entry& de = *it;
      const std::string name = Utf8Of(de.path().filename());
      const bool is_dir = de.is_directory(e2);
      // Hidden ('.' names: .git, .cache, ...) and links (could point outside
      // the folder) are neither listed nor walked into.
      if (name.empty() || name[0] == '.' || de.is_symlink(e2)) {
        if (is_dir) it.disable_recursion_pending();
        continue;
      }
      if (is_dir || !de.is_regular_file(e2)) continue;
      const std::string rel = Utf8Of(de.path().lexically_relative(mod_root));
      bool rel_ok = !rel.empty() && rel[0] != '/' && rel.find("..") == std::string::npos;
      for (const char c : rel)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F || c == '\\' || c == ':') rel_ok = false;
      if (!rel_ok) {
        notes.push_back("skipped " + root_name + "/" + mod + "/" + rel + ": name not allowed in the manifest");
        continue;
      }
      if (BlockedModExtension(de.path())) {
        notes.push_back("skipped " + root_name + "/" + mod + "/" + rel + ": programs and scripts are never served");
        continue;
      }
      const uint64_t size = de.file_size(e2);
      if (e2) continue;
      const int64_t mtime = static_cast<int64_t>(de.last_write_time(e2).time_since_epoch().count());
      if (e2) continue;
      found.push_back({rel, de.path(), size, mtime});
      mod_bytes += size;
    }
    if (wec) notes.push_back("could not read all of " + root_name + "/" + mod + " (" + wec.message() + ")");

    // A mod goes in whole or not at all: half a mod is worse than none.
    if (st->file_count + found.size() > kModFilesMax || st->bytes + mod_bytes > kModBytesMax) {
      notes.push_back("limit of " + std::to_string(kModFilesMax) + " files / 4 GB reached: skipped \"" +
                      mod + "\" and the rest");
      break;
    }
    std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.rel < b.rel; });

    std::string lines;
    size_t count = 0;
    uint64_t bytes = 0;
    for (const Found& f : found) {
      ModHashEntry& ce = cache[f.abs];
      if (ce.size != f.size || ce.mtime != f.mtime || ce.hash == 0) {
        uint64_t h = 0;
        if (!HashModFile(f.abs, &h)) {
          notes.push_back("could not read " + root_name + "/" + mod + "/" + f.rel + "; skipped");
          cache.erase(f.abs);
          continue;
        }
        ce.size = f.size;
        ce.mtime = f.mtime;
        ce.hash = h;
      }
      ce.seen = true;
      char hex[17];
      std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(ce.hash));
      lines += "file\t" + mod + "\t" + f.rel + "\t" + std::to_string(f.size) + "\t" + hex + "\n";
      st->files[mod + "/" + f.rel] = ModFile{f.abs, f.size};
      ++count;
      bytes += f.size;
    }
    const bool req = all_required || required.count(mod) != 0;
    st->manifest += "mod\t" + mod + "\t" + (req ? "1" : "0") + "\t" + std::to_string(count) + "\t" +
                    std::to_string(bytes) + "\n" + lines;
    (req ? st->required : st->optional) += 1;
    st->file_count += count;
    st->bytes += bytes;
    included.insert(mod);
  }
  for (const auto& n : required)
    if (!included.count(n))
      notes.push_back("required mod \"" + n + "\" is not in " + root_name + "/");

  // Forget files that are gone, so the cache does not grow forever.
  for (auto it = cache.begin(); it != cache.end();) {
    if (!it->second.seen) {
      it = cache.erase(it);
    } else {
      it->second.seen = false;
      ++it;
    }
  }
  st->crc = st->manifest.empty()
                ? 0
                : Crc32(reinterpret_cast<const uint8_t*>(st->manifest.data()), st->manifest.size());
  return st;
}

fs::path ModsRootPath(const std::string& dir) {
  fs::path root = PathFromUtf8(dir);
  if (root.is_relative()) root = fs::path(g_dir) / root;
  return root;
}

// One rebuild pass; publishes the new state only when the manifest changed.
// Called once at boot (before any thread serves it) and then only from
// ModsLoop, which owns the hash cache.
void RefreshMods(bool boot) {
  static ModHashCache cache;
  static std::vector<std::string> last_notes;
  if (g_shutting_down.load()) return;
  std::string dir, required;
  {
    std::lock_guard<std::mutex> lk(g_ident_mtx);
    dir = g_ident.mods_dir;
    required = g_ident.mods_required;
  }
  std::vector<std::string> notes;
  std::shared_ptr<ModsState> st;
  try {
    st = BuildMods(ModsRootPath(dir), required, cache, notes);
  } catch (const std::exception& e) {
    // Keep serving the last good manifest.
    notes.push_back(std::string("scan failed: ") + e.what());
  }
  if (g_shutting_down.load()) return;
  if (notes != last_notes) {
    for (const auto& n : notes) LogInfo("mods: %s\n", n.c_str());
    last_notes = notes;
  }
  if (!st) return;
  bool changed;
  {
    std::lock_guard<std::mutex> lk(g_mods_mtx);
    changed = st->manifest != g_mods->manifest;
    if (changed) g_mods = st;
  }
  if (changed || boot) {
    if (st->manifest.empty())
      LogInfo("mods: none (%s/ next to the exe)\n", dir.c_str());
    else
      LogInfo("mods: %d required, %d optional, %zu files, %s (crc %08x)\n", st->required, st->optional,
              st->file_count, HumanBytes(st->bytes).c_str(), st->crc);
  }
}

void ModsLoop() {
  while (!g_stop_requested && !g_shutting_down.load()) {
    try {
#ifdef LARECOMP_RELAY_TESTING
      if (g_test_mods_hook) g_test_mods_hook();
#endif
      {
        std::unique_lock<std::mutex> lk(g_mods_wake_mtx);
        g_mods_wake.wait_for(lk, std::chrono::seconds(5), [] {
          return g_mods_dirty || g_stop_requested || g_shutting_down.load();
        });
        g_mods_dirty = false;
      }
      if (g_stop_requested || g_shutting_down.load()) return;
      RefreshMods(false);
    } catch (const std::exception& e) {
      LogInfo("ERROR mods thread: %s\n", e.what());
    } catch (...) {
      LogInfo("ERROR mods thread: unknown exception\n");
    }
  }
}

namespace http = larecomp::online::http;

bool ShutdownRequested() { return g_shutting_down.load() || g_stop_requested; }

// Wait for bytes to read in short slices so a connected client that sends
// nothing cannot hold a worker past a shutdown request.
int ReceiveWithShutdown(socket_t s, char* data, int size, http::Deadline deadline) {
  for (;;) {
    if (ShutdownRequested()) return -1;
    const auto now = http::Clock::now();
    if (now >= deadline) return -1;
    const auto slice = (std::min)(deadline, now + std::chrono::milliseconds(100));
    if (http::Ready(s, false, slice)) return recv(s, data, size, 0);
  }
}

// The clock and the socket calls of a transfer. A test gives its own, so that it
// moves the time itself.
struct SocketIo {
  http::Deadline Now() { return http::Clock::now(); }
  bool Ready(socket_t s, bool write, http::Deadline until) { return http::Ready(s, write, until); }
  int Send(socket_t s, const char* data, int size) {
    return static_cast<int>(send(s, data, size, larecomp::online::SendFlags()));
  }
};

// Send with the same short slices; with a non-zero idle timeout the transfer
// may take as long as it keeps progressing.
template <typename Io = SocketIo>
bool SendWithShutdown(socket_t s, const char* data, size_t size, http::Deadline deadline,
                      std::chrono::milliseconds idle = std::chrono::milliseconds(0), Io&& io = Io{}) {
  auto idle_deadline = idle.count() > 0 ? io.Now() + idle : deadline;
  while (size) {
    if (ShutdownRequested()) return false;
    const auto now = io.Now();
    const auto limit = (std::min)(deadline, idle_deadline);
    if (now >= limit) return false;
    const auto slice = (std::min)(limit, now + std::chrono::milliseconds(100));
    if (!io.Ready(s, true, slice)) continue;
    const int count = static_cast<int>(size > 65536 ? 65536 : size);
    const int n = io.Send(s, data, count);
    if (n <= 0) return false;
    data += n;
    size -= static_cast<size_t>(n);
    if (idle.count() > 0) idle_deadline = io.Now() + idle;
  }
  return true;
}

template <typename Io = SocketIo>
bool SendHttpHead(socket_t c, const char* status, const char* ctype, uint64_t length,
                  http::Deadline deadline, Io&& io = Io{}) {
  std::string h = "HTTP/1.1 ";
  h += status;
  h += "\r\nContent-Type: ";
  h += ctype;
  h += "\r\nContent-Length: " + std::to_string(length);
  h += "\r\nConnection: close\r\nCache-Control: no-store";
  // The panel runs only its own inline script and style, talks to its own
  // origin, and may not be framed.
  if (std::strncmp(ctype, "text/html", 9) == 0)
    h += "\r\nContent-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
         "style-src 'unsafe-inline'; img-src data:; connect-src 'self'; base-uri 'none'; "
         "form-action 'none'; frame-ancestors 'none'\r\nX-Content-Type-Options: nosniff";
  h += "\r\n\r\n";
  return SendWithShutdown(c, h.data(), h.size(), deadline, std::chrono::milliseconds(0), io);
}

template <typename Io = SocketIo>
void SendHttpReply(socket_t c, const char* status, const char* ctype, const std::string& body,
                   http::Deadline deadline, Io&& io = Io{}) {
  if (SendHttpHead(c, status, ctype, body.size(), deadline, io) && !body.empty())
    SendWithShutdown(c, body.data(), body.size(), deadline, std::chrono::milliseconds(0), io);
}

template <typename Io = SocketIo>
void ServeModFile(socket_t c, ModFile f, http::Deadline deadline,
                  std::chrono::milliseconds idle = std::chrono::seconds(30), Io&& io = Io{}) {
  const auto header_deadline = (std::min)(deadline, io.Now() + idle);
  std::ifstream in(f.abs, std::ios::binary);
  std::error_code ec;
  const uint64_t size_now = in ? fs::file_size(f.abs, ec) : 0;
  if (!in || ec) {
    SendHttpReply(c, "404 Not Found", "text/plain", "not found", header_deadline, io);
  } else if (size_now != f.size) {
    // Changed since the manifest was built; the next pass lists it again.
    SendHttpReply(c, "503 Service Unavailable", "text/plain", "file changed; fetch the manifest again",
                  header_deadline, io);
  } else {
    if (!SendHttpHead(c, "200 OK", "application/octet-stream", f.size, header_deadline, io)) return;
    std::vector<char> buf(kDownloadChunk);
    uint64_t left = f.size;
    while (left > 0) {
      const size_t want = left < buf.size() ? static_cast<size_t>(left) : buf.size();
      in.read(buf.data(), static_cast<std::streamsize>(want));
      const std::streamsize got = in.gcount();
      // A short file ends the body early; the client sees fewer bytes than
      // Content-Length and the hash check fails, so it retries.
      if (got <= 0 || !SendWithShutdown(c, buf.data(), static_cast<size_t>(got), deadline, idle, io)) break;
      left -= static_cast<uint64_t>(got);
    }
  }
}

std::string JsonEscape(const char* s) {
  std::string o;
  for (const char* p = s; *p; ++p) {
    unsigned char c = static_cast<unsigned char>(*p);
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) {
          char b[8];
          std::snprintf(b, sizeof(b), "\\u%04x", c);
          o += b;
        } else {
          o += static_cast<char>(c);
        }
    }
  }
  return o;
}

bool IsLoopbackIp(uint32_t net_ip) {
  return (ntohl(net_ip) >> 24) == 127;
}

enum class HttpGate { kNotFound, kPublicMod, kLoopback };

// Public routes are the mod manifest and files; everything else (dashboard,
// API, status, drain) answers loopback clients only and looks absent otherwise.
HttpGate GateHttpRequest(const std::string& method, const std::string& path, uint32_t peer_ip_net) {
  namespace br = larecomp::browser;
  const std::string file_prefix = br::kModFilePrefix;
  if (method == "GET" && (path == br::kModManifestPath ||
                          path.compare(0, file_prefix.size(), file_prefix) == 0))
    return HttpGate::kPublicMod;
  if (!IsLoopbackIp(peer_ip_net)) return HttpGate::kNotFound;
  return HttpGate::kLoopback;
}

std::string BuildStatusJson() {
  std::string j = "{\"service\":\"" + std::string(kServiceName) + "\",\"version\":\"" +
                  JsonEscape(kServerVersion) + "\"";
  j += ",\"started\":" + std::to_string(static_cast<long long>(g_started_unix));
  j += ",\"pid\":" + std::to_string(static_cast<long long>(ProcessId()));
  j += ",\"peers\":" + std::to_string(g_status_peers.load());
  j += ",\"hosts\":" + std::to_string(g_status_hosts.load());
  j += ",\"active_rooms\":" + std::to_string(g_status_active_rooms.load());
  j += ",\"version_refused\":" + std::to_string(g_status_version_refused.load());
  {
    std::lock_guard<std::mutex> lk(g_ident_mtx);
    j += ",\"online_version_min\":" + std::to_string(g_ident.online_version_min);
    j += ",\"online_version_max\":" + std::to_string(g_ident.online_version_max);
  }
  static const char* const kLinkText[] = {"off", "hub-down", "hub-up", "spoke-down", "spoke-up"};
  j += ",\"link\":\"" + std::string(kLinkText[g_status_link.load()]) + "\"";
  j += ",\"draining\":";
  j += g_drain_active.load() ? "true" : "false";
  // For the installer: this relay can be drained without its players losing their proofs.
  j += ",\"drain_keeps_proofs\":true";
  j += ",\"search_routing\":\"";
  j += SearchRoutingName(static_cast<SearchRouting>(g_search_routing_mode.load()));
  j += "\"";
  j += ",\"port1001_broadcasts\":" + std::to_string(g_port1001_broadcasts.load(std::memory_order_relaxed));
  j += ",\"port1001_broadcasts_with_host\":" +
       std::to_string(g_port1001_broadcasts_with_host.load(std::memory_order_relaxed));
  j += ",\"port1001_broadcasts_by_hosts\":" +
       std::to_string(g_port1001_broadcasts_by_hosts.load(std::memory_order_relaxed));
  j += ",\"port1001_len_0\":" +
       std::to_string(g_port1001_len_buckets[0].load(std::memory_order_relaxed));
  j += ",\"port1001_len_1_15\":" +
       std::to_string(g_port1001_len_buckets[1].load(std::memory_order_relaxed));
  j += ",\"port1001_len_16_63\":" +
       std::to_string(g_port1001_len_buckets[2].load(std::memory_order_relaxed));
  j += ",\"port1001_len_64_255\":" +
       std::to_string(g_port1001_len_buckets[3].load(std::memory_order_relaxed));
  j += ",\"port1001_len_256_plus\":" +
       std::to_string(g_port1001_len_buckets[4].load(std::memory_order_relaxed));
  j += ",\"search_answered_by_host\":" +
       std::to_string(g_search_answered_by_host.load(std::memory_order_relaxed));
  j += ",\"search_answered_by_non_host\":" +
       std::to_string(g_search_answered_by_non_host.load(std::memory_order_relaxed));
  j += ",\"search_replies_from_hosts\":" +
       std::to_string(g_search_replies_from_hosts.load(std::memory_order_relaxed));
  j += ",\"search_replies_from_non_hosts\":" +
       std::to_string(g_search_replies_from_non_hosts.load(std::memory_order_relaxed));
  j += ",\"non_host_unicasts_to_searcher\":" +
       std::to_string(g_non_host_unicasts_to_searcher.load(std::memory_order_relaxed));
  j += ",\"search_reply_delay_lt_500\":" +
       std::to_string(g_search_reply_delay[0].load(std::memory_order_relaxed));
  j += ",\"search_reply_delay_le_2s\":" +
       std::to_string(g_search_reply_delay[1].load(std::memory_order_relaxed));
  j += ",\"search_reply_delay_le_10s\":" +
       std::to_string(g_search_reply_delay[2].load(std::memory_order_relaxed));
#ifdef LARECOMP_RELAY_TESTING
  j += ",\"bcast_peer_visits\":" + std::to_string(g_test_bcast_peer_visits.load(std::memory_order_relaxed));
  j += ",\"budget_drop_peer\":" +
       std::to_string(g_test_budget_drops[kClassAll].load(std::memory_order_relaxed));
  j += ",\"budget_drop_discovery\":" +
       std::to_string(g_test_budget_drops[kClassDiscovery].load(std::memory_order_relaxed));
  j += ",\"budget_drop_unanswered\":" +
       std::to_string(g_test_budget_drops[kClassUnanswered].load(std::memory_order_relaxed));
#endif
  j += "}";
  return j;
}

std::string QueryParam(const std::string& q, const std::string& key) {
  size_t i = 0;
  while (i < q.size()) {
    size_t amp = q.find('&', i);
    std::string kv = q.substr(i, amp == std::string::npos ? std::string::npos : amp - i);
    size_t eq = kv.find('=');
    if (eq != std::string::npos && kv.substr(0, eq) == key) return kv.substr(eq + 1);
    if (amp == std::string::npos) break;
    i = amp + 1;
  }
  return "";
}

// Minimal HTTP/1.1 server for the dashboard. Bounded workers, one
// request per connection (Connection: close). Everything is token-gated but
// the mods (GET /mods/manifest, GET /mods/file/<mod>/<path>), which every
// player may fetch. The dashboard, API, /status and /drain answer loopback
// clients only; everyone else gets 404 for them. File bodies use their own
// bounded set of threads.
// Listens on all interfaces, unless the relay itself was bound to loopback
// (a local-only relay keeps its dashboard local too).
void HttpServer(uint16_t port, uint32_t relay_bind_net, size_t per_ip) {
  try {
  socket_t ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (ls == INVALID_SOCKET) return;
  larecomp::online::NoSigpipe(ls);
  int yes = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  const bool loopback = (ntohl(relay_bind_net) >> 24) == 127;
  a.sin_addr.s_addr = loopback ? relay_bind_net : htonl(INADDR_ANY);
  if (bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == SOCKET_ERROR) {
    LogInfo("admin dashboard bind :%u failed (err %d)\n", port, LARECOMP_LASTERR);
    LARECOMP_CLOSESOCK(ls);
    return;
  }
  if (listen(ls, 8) == SOCKET_ERROR) {
    LogInfo("admin dashboard listen :%u failed (err %d)\n", port, LARECOMP_LASTERR);
    LARECOMP_CLOSESOCK(ls);
    return;
  }
  g_http_bound = true;
  LogInfo("admin dashboard: http://127.0.0.1:%u/ (key file: %srelay_admin.key)\n", port, g_dir.c_str());
  LogInfo("mods (public): http://127.0.0.1:%u%s\n", port, larecomp::browser::kModManifestPath);

  std::mutex say_mtx;
  std::vector<RecentSay> said_lately;  // under say_mtx
  http::Connections connections([port, &say_mtx, &said_lately](socket_t c, uint32_t peer_ip, http::Deadline read_deadline,
                                   const http::Connections::Lease& lease) -> bool {
    // The headers were read ahead by the connection pool's own thread, so a
    // silent socket never holds one of the workers.
    std::string req = lease ? lease->preread : std::string();
    char b[2048];
    for (;;) {
      const size_t end = req.find("\r\n\r\n");
      if (end != std::string::npos) {
        if (end + 4 > 16 * 1024) return false;
        break;
      }
      if (req.size() > 16 * 1024) return false;
      int r = ReceiveWithShutdown(c, b, sizeof(b), read_deadline);
      if (r <= 0) return false;
      req.append(b, r);
    }
    const auto write_deadline = http::Clock::now() + std::chrono::seconds(120);
    std::string method, target;
    size_t sp1 = req.find(' ');
    size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : req.find(' ', sp1 + 1);
    if (sp1 != std::string::npos && sp2 != std::string::npos) {
      method = req.substr(0, sp1);
      target = req.substr(sp1 + 1, sp2 - sp1 - 1);
    }
    std::string path = target, query;
    size_t qm = target.find('?');
    if (qm != std::string::npos) {
      path = target.substr(0, qm);
      query = target.substr(qm + 1);
    }

    auto reply = [&](const char* status, const char* ctype, const std::string& body) {
      SendHttpReply(c, status, ctype, body, write_deadline);
    };

    // Public: the mods. Everything else is loopback-only.
    namespace br = larecomp::browser;
    const std::string file_prefix = br::kModFilePrefix;
    const HttpGate gate = GateHttpRequest(method, path, peer_ip);
    if (gate == HttpGate::kNotFound) {
      reply("404 Not Found", "text/plain", "not found");
      return false;
    }
    if (gate == HttpGate::kPublicMod && path == br::kModManifestPath) {
      reply("200 OK", "text/plain; charset=utf-8", ModsSnapshot()->manifest);
      return false;
    }
    if (gate == HttpGate::kPublicMod && path.compare(0, file_prefix.size(), file_prefix) == 0) {
      const std::string key = UrlDecode(path.substr(file_prefix.size()), false);
      bool ok = !key.empty() && key[0] != '/' && key.find("..") == std::string::npos &&
                key.find_first_of("\\:") == std::string::npos;
      for (const char ch : key)
        if (static_cast<unsigned char>(ch) < 0x20) ok = false;
      if (!ok) {
        reply("400 Bad Request", "text/plain", "bad path");
        return false;
      }
      // Only what the manifest lists: the path is a key, never opened as is.
      const auto mods = ModsSnapshot();
      const auto it = mods->files.find(key);
      if (it == mods->files.end()) {
        reply("404 Not Found", "text/plain", "not found");
        return false;
      }
      if (!StartDownload(peer_ip)) {
        reply("503 Service Unavailable", "text/plain", "too many downloads; try again shortly");
        return false;
      }
      try {
        const ModFile file = it->second;
        std::thread([c, file, lease, peer_ip] {
          try { ServeModFile(c, file, http::Clock::now() + std::chrono::hours(24)); } catch (...) {}
          http::ShutdownWrite(c);
          LARECOMP_CLOSESOCK(c);
          FinishDownload(peer_ip);
        }).detach();
      } catch (...) {
        FinishDownload(peer_ip);
        reply("503 Service Unavailable", "text/plain", "cannot start download");
        return false;
      }
      return true;
    }

    if (path != "/status") {
      using larecomp::online::LowerAscii;
      std::string host, origin;
      bool have_host = false, have_origin = false;
      size_t pos = req.find("\r\n") + 2;
      while (pos < req.size()) {
        const size_t end = req.find("\r\n", pos);
        if (end == pos || end == std::string::npos) break;
        const std::string line = req.substr(pos, end - pos);
        pos = end + 2;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string name = LowerAscii(TrimAscii(line.substr(0, colon)));
        if (name != "host" && name != "origin") continue;
        bool& seen = name == "host" ? have_host : have_origin;
        if (seen) {
          reply("403 Forbidden", "text/plain", "duplicate header");
          return false;
        }
        seen = true;
        (name == "host" ? host : origin) = LowerAscii(TrimAscii(line.substr(colon + 1)));
      }
      const std::string suffix = ":" + std::to_string(port);
      // Local service tools post to /drain without a browser Origin.
      if ((host != "localhost" + suffix && host != "127.0.0.1" + suffix) ||
          (have_origin && origin != "http://" + host) ||
          (method == "POST" && !have_origin && path != "/drain")) {
        reply("403 Forbidden", "text/plain", "bad host or origin");
        return false;
      }
      const bool change = path == "/drain" || path == "/api/kick" || path == "/api/ban" ||
                          path == "/api/unban" || path == "/api/name" || path == "/api/say";
      if (method != (change ? "POST" : "GET")) {
        reply("405 Method Not Allowed", "text/plain", "method not allowed");
        return false;
      }
    }
    if (path == "/status" && method == "GET") {
      reply("200 OK", "application/json", BuildStatusJson());
    } else if (path == "/drain" && method == "POST") {
      if (!larecomp::online::ConstTimeEqual(QueryParam(query, "key"), g_token)) {
        reply("403 Forbidden", "text/plain", "bad or missing ?key=");
      } else {
        RequestDrain();
        reply("200 OK", "application/json", "{\"ok\":true,\"draining\":true}");
      }
    } else if (path == "/" || path == "/index.html") {
      reply("200 OK", "text/html; charset=utf-8", larecomp::relay::DashboardHtml());
    } else if (!larecomp::online::ConstTimeEqual(QueryParam(query, "key"), g_token)) {
      reply("403 Forbidden", "text/plain", "bad or missing ?key=");
    } else if (path == "/api/state") {
      // Ask for a snapshot; when the last one is old (nobody was watching),
      // wait for the main loop to publish one built after this request.
      const int64_t asked = NowMs();
      g_state_demand_ms.store(asked, std::memory_order_relaxed);
      std::string j;
      {
        std::unique_lock<std::mutex> lk(g_mtx);
        const bool fresh =
            g_json_cv.wait_for(lk, std::chrono::milliseconds(1500), [&] {
              return asked - g_json_built_ms.load(std::memory_order_relaxed) <= kSnapshotFreshMs;
            });
        j = g_json;
        if (!fresh && !j.empty() && j[0] == '{') j.insert(1, "\"stale\":true,");
      }
      reply("200 OK", "application/json", j);
    } else if (path == "/api/kick" || path == "/api/ban" || path == "/api/unban") {
      in_addr ia{};
      std::string ips = QueryParam(query, "ip");
      // One player: kick / ban by session (sid=, min=), unban by number (id=).
      const std::string who = QueryParam(query, path == "/api/unban" ? "id" : "sid");
      if (!who.empty()) {
        const std::string min = QueryParam(query, "min");
        AdminCmd cmd{};
        int minutes = kKickMinutesDefault;
        uint64_t number = 0;
        auto parse = [](const std::string& text, auto& out, int base) {
          const auto got = std::from_chars(text.data(), text.data() + text.size(), out, base);
          return got.ec == std::errc() && got.ptr == text.data() + text.size();
        };
        const bool unban = path == "/api/unban";
        if (!parse(who, number, unban ? 10 : 16) || (unban && number > 0xFFFFFFFFu) ||
            (!min.empty() && (!parse(min, minutes, 10) || minutes < 1 || minutes > kKickMinutesMax))) {
          reply("400 Bad Request", "text/plain", "bad player or time");
          return false;
        }
        cmd.type = path == "/api/kick" ? 4 : unban ? 6 : 5;
        cmd.sid = unban ? 0 : number;
        cmd.id = unban ? static_cast<uint32_t>(number) : 0;
        cmd.minutes = minutes;
        {
          std::lock_guard<std::mutex> lk(g_mtx);
          g_cmds.push_back(cmd);
        }
        reply("200 OK", "application/json", "{\"ok\":true}");
      } else if (inet_pton(AF_INET, ips.c_str(), &ia) == 1) {
        AdminCmd cmd;
        cmd.type = path == "/api/kick" ? 0 : (path == "/api/ban" ? 1 : 2);
        cmd.ip_net = ia.s_addr;
        {
          std::lock_guard<std::mutex> lk(g_mtx);
          g_cmds.push_back(cmd);
        }
        reply("200 OK", "application/json", "{\"ok\":true}");
      } else {
        reply("400 Bad Request", "text/plain", "bad ip");
      }
    } else if (path == "/api/say") {
      AdminCmd cmd{3, 0};
      cmd.text = UrlDecode(QueryParam(query, "text"));
      const std::string room = QueryParam(query, "room");
      in_addr ia{};
      if (!larecomp::chat::ValidText(cmd.text)) {
        reply("400 Bad Request", "text/plain", "text must be 1 to 240 bytes of UTF-8 on one line");
      } else if (!room.empty() && (inet_pton(AF_INET, room.c_str(), &ia) != 1 || !ia.s_addr)) {
        reply("400 Bad Request", "text/plain", "bad room");
      } else {
        cmd.room = ntohl(ia.s_addr);
        {
          std::lock_guard<std::mutex> lk(say_mtx);
          const int64_t now = NowMs();
          std::erase_if(said_lately, [&](const RecentSay& s) { return now - s.at_ms >= kSayRepeatMs; });
          for (const RecentSay& s : said_lately) {
            if (s.room == cmd.room && s.text == cmd.text) {
              reply("409 Conflict", "text/plain",
                    "That message was just sent there. Wait a few seconds to send it again.");
              return false;
            }
          }
          said_lately.push_back({cmd.text, cmd.room, now});
        }
        cmd.said = std::make_shared<std::promise<SayResult>>();
        std::future<SayResult> answer = cmd.said->get_future();
        {
          std::lock_guard<std::mutex> lk(g_mtx);
          g_cmds.push_back(std::move(cmd));
        }
        if (answer.wait_for(std::chrono::seconds(2)) == std::future_status::ready) {
          const SayResult r = answer.get();
          reply("200 OK", "application/json",
                "{\"ok\":true,\"players\":" + std::to_string(r.players) +
                    ",\"in_sessions\":" + std::to_string(r.in_sessions) + "}");
        } else {
          // Still queued for the main loop, so it may yet be sent.
          reply("503 Service Unavailable", "text/plain", "No answer yet. The message may still go out.");
        }
      }
    } else if (path == "/api/name") {
      if (SaveName(UrlDecode(QueryParam(query, "name")))) {
        std::string n;
        {
          std::lock_guard<std::mutex> lk(g_ident_mtx);
          n = g_server_name;
        }
        reply("200 OK", "application/json", "{\"ok\":true,\"name\":\"" + JsonEscape(n.c_str()) + "\"}");
      } else {
        reply("500 Internal Server Error", "text/plain", "could not write relay_name.txt");
      }
    } else {
      reply("404 Not Found", "text/plain", "not found");
    }
    return false;
  }, per_ip, std::chrono::seconds(10), std::chrono::milliseconds(200), std::chrono::seconds(1),
     /*preread_headers=*/true);
  for (;;) {
    try {
      if (g_stop_requested || g_shutting_down.load()) break;
#ifdef LARECOMP_RELAY_TESTING
      if (g_test_http_hook) g_test_http_hook();
#endif
      if (!http::Ready(ls, false, http::Clock::now() + std::chrono::milliseconds(200))) continue;
      sockaddr_in cli{};
      socklen_t cl = sizeof(cli);
      socket_t c = accept(ls, reinterpret_cast<sockaddr*>(&cli), &cl);
      if (c == INVALID_SOCKET) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        continue;
      }
      larecomp::online::NoSigpipe(c);
      if (!connections.Add(c, cli.sin_addr.s_addr)) connections.Refuse(c);
    } catch (const std::exception& e) {
      LogInfo("ERROR http loop: %s\n", e.what());
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } catch (...) {
      LogInfo("ERROR http loop: unknown exception\n");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
  LARECOMP_CLOSESOCK(ls);
  g_http_bound = false;
  } catch (const std::exception& e) {
    g_http_bound = false;
    LogInfo("ERROR http thread: %s\n", e.what());
  } catch (...) {
    g_http_bound = false;
    LogInfo("ERROR http thread: unknown exception\n");
  }
}

// Tells the master server in server.toml (if any) that this relay is up,
// every kAnnounceEverySec. Own thread and own socket: resolving the master's
// name can block, and the relay loop must not. The master checks the claim by
// asking the announced address for details before it lists anything.
// A relay bound to loopback (--bind 127.0.0.1) that announces to a master on
// loopback sends from loopback too, so that no socket of it sits on every
// interface; a master anywhere else is announced to from the plain socket, as
// before (a loopback relay behind a tunnel can still list itself on a public
// master).
void AnnounceLoop(uint16_t relay_port, uint32_t relay_bind_net,
                  int every_sec = larecomp::browser::kAnnounceEverySec) {
  try {
  namespace br = larecomp::browser;
  socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) {
    LogInfo("master announce: socket failed (err %d); this relay will not be listed\n", LARECOMP_LASTERR);
    return;
  }
  bool s_local = false;  // `s` is bound to the relay's loopback address
  const bool relay_loopback = (ntohl(relay_bind_net) >> 24) == 127;
  std::string last_error = "<nothing sent yet>";
  for (;;) {
    if (g_drain_active.load() || g_shutting_down.load() || g_stop_requested) {
      LogInfo("master announce: stopped (draining)\n");
      LARECOMP_CLOSESOCK(s);
      return;
    }
    try {
    Identity id;
    {
      std::lock_guard<std::mutex> lk(g_ident_mtx);
      id = g_ident;
    }
    if (!id.master_host.empty()) {
      addrinfo hints{};
      hints.ai_family = AF_INET;
      hints.ai_socktype = SOCK_DGRAM;
      addrinfo* res = nullptr;
      const std::string service = std::to_string(id.master_port);
      std::string error;
      if (getaddrinfo(id.master_host.c_str(), service.c_str(), &hints, &res) == 0 && res) {
        const bool want_local =
            relay_loopback && (ntohl(reinterpret_cast<const sockaddr_in*>(res->ai_addr)->sin_addr.s_addr) >> 24) == 127;
        if (want_local != s_local) {
          socket_t n = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
          bool ok = n != INVALID_SOCKET;
          if (ok && want_local) {
            sockaddr_in local{};
            local.sin_family = AF_INET;
            local.sin_addr.s_addr = relay_bind_net;
            ok = bind(n, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != SOCKET_ERROR;
          }
          if (ok) {
            LARECOMP_CLOSESOCK(s);
            s = n;
            s_local = want_local;
          } else if (n != INVALID_SOCKET) {
            LARECOMP_CLOSESOCK(n);
          }
        }
        br::AnnounceMsg m{};
        m.hdr.magic = kMagic;
        m.hdr.version = kProtocolVersion;
        m.hdr.type = br::kAnnounce;
        std::memcpy(m.secret, g_secret, sizeof(m.secret));
        m.public_port = id.public_port ? id.public_port : relay_port;
        std::snprintf(m.public_host, sizeof(m.public_host), "%s", id.public_host.c_str());
        if (sendto(s, reinterpret_cast<const char*>(&m), sizeof(m), larecomp::online::SendFlags(), res->ai_addr,
                   static_cast<int>(res->ai_addrlen)) == SOCKET_ERROR)
          error = "send failed (err " + std::to_string(LARECOMP_LASTERR) + ")";
        freeaddrinfo(res);
      } else {
        error = "cannot resolve " + id.master_host;
      }
      if (error != last_error) {
        if (error.empty())
          LogInfo("master announce: sending to %s as %s\n",
                  (id.master_host + ":" + std::to_string(id.master_port)).c_str(),
                  id.public_host.empty() ? "<this machine's IP>" :
                      (id.public_host + ":" + std::to_string(id.public_port ? id.public_port : relay_port)).c_str());
        else
          LogInfo("master announce: %s\n", error.c_str());
        last_error = error;
      }
    }
    } catch (const std::exception& e) {
      LogInfo("ERROR announce thread: %s\n", e.what());
    } catch (...) {
      LogInfo("ERROR announce thread: unknown exception\n");
    }
    {
      std::unique_lock<std::mutex> lk(g_drain_wake_mtx);
      if (g_drain_wake.wait_for(lk, std::chrono::seconds(every_sec),
                                [] {
                                  return g_drain_active.load() || g_shutting_down.load() ||
                                         g_stop_requested;
                                })) {
        LogInfo("master announce: stopped (draining)\n");
        LARECOMP_CLOSESOCK(s);
        return;
      }
    }
  }
  } catch (const std::exception& e) {
    LogInfo("ERROR announce thread: %s\n", e.what());
  } catch (...) {
    LogInfo("ERROR announce thread: unknown exception\n");
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  larecomp::online::LogWriterScope log_writer;

  // Host config -- set it in server.toml in the data directory (see server.toml.example)
  // or as command-line args:  larecomp_relay_server [--bind <ip>] [--port <n>] [--data-dir <dir>]
  //                       or: larecomp_relay_server [bind_ip] [port]      (the older form)
  //   bind_ip : which local network to listen on. "0.0.0.0" (default) = ALL
  //             interfaces -- normal, and what works for a public IP, playit.gg
  //             or Hamachi. Give a specific LAN/Hamachi IP only to restrict the
  //             relay's UDP port to that one adapter (its HTTP port, port + 1,
  //             stays on every interface unless the address is 127.x, as it
  //             always did); --bind 127.0.0.1 keeps the relay (and its
  //             dashboard) on this machine, which is what a local test wants:
  //             nothing reaches it from the network and Windows Firewall has
  //             nothing to ask. LARECOMP_BIND in the environment does the same
  //             when no bind_ip is given.
  //   port    : UDP port (default 31000). Players / the tunnel must use this.
  //   data_dir: directory holding server.toml, relay_state.txt, relay_admin.key,
  //             relay_name.txt, relay_icon.png and the ban list (default: the
  //             program's own folder).
  // The two forms are not mixed. With --bind or --port a wrong value stops the
  // relay with a message (a typo must not open the port wider than asked);
  // the positional form keeps its old leniency (a wrong bind_ip warns and
  // listens on every interface).
  if (argc == 2 && (!std::strcmp(argv[1], "--help") || !std::strcmp(argv[1], "-h"))) {
    std::printf("usage: %s [--bind <ip>] [--port <n>] [--data-dir <dir>]\n   or: %s [bind_ip] [port]\n"
                "  --bind <ip>  listen on this local IPv4 address only (default: every interface; "
                "LARECOMP_BIND sets it from the environment)\n  --port <n>   UDP port (default %u)\n"
                "  --data-dir <dir>  data folder (default: the program's folder)\n",
                argv[0], argv[0], unsigned(kServerPort));
    return 0;
  }
  const char* bind_option = nullptr;
  const char* port_option = nullptr;
  const char* data_dir_option = nullptr;
  std::vector<const char*> positional;
  for (int i = 1; i < argc; ++i) {
    const bool is_bind = !std::strcmp(argv[i], "--bind"), is_port = !std::strcmp(argv[i], "--port"),
               is_data = !std::strcmp(argv[i], "--data-dir");
    if ((is_bind || is_port || is_data) && i + 1 >= argc) {
      LogInfo("%s needs a value (see --help)\n", argv[i]);
      return 2;
    }
    if (is_bind) {
      bind_option = argv[++i];
    } else if (is_port) {
      port_option = argv[++i];
    } else if (is_data) {
      data_dir_option = argv[++i];
    } else if (!std::strncmp(argv[i], "--bind=", 7)) {
      bind_option = argv[i] + 7;
    } else if (!std::strncmp(argv[i], "--port=", 7)) {
      port_option = argv[i] + 7;
    } else if (!std::strncmp(argv[i], "--data-dir=", 11)) {
      data_dir_option = argv[i] + 11;
    } else {
      positional.push_back(argv[i]);
    }
  }
  const bool option_form = bind_option || port_option;
  if (option_form && !positional.empty()) {
    LogInfo("give --bind and --port, or the positional [bind_ip] [port], not both (see --help)\n");
    return 2;
  }
  std::string bind_ip;
  std::string bind_source = "default (all interfaces)";
  uint16_t port = kServerPort;
  if (port_option) {
    char* end = nullptr;
    const long p = std::strtol(port_option, &end, 10);
    if (!*port_option || *end || p < 1 || p > 65535) {
      LogInfo("--port \"%s\": not a port (1..65535)\n", port_option);
      return 2;
    }
    port = static_cast<uint16_t>(p);
  }
  if (!option_form && !positional.empty()) {
    if (positional[0][0]) {
      bind_ip = positional[0];
      bind_source = "argument";
    }
    const int port_arg = (positional.size() >= 2 && positional[1][0]) ? std::atoi(positional[1]) : kServerPort;
    port = (port_arg > 0 && port_arg <= 65535) ? static_cast<uint16_t>(port_arg) : kServerPort;
  }
  if (bind_ip.empty()) {
    // --bind, else LARECOMP_BIND, else every interface (strict: a wrong value stops the relay).
    larecomp::online::BindAddress wanted;
    std::string error;
    if (!larecomp::online::ResolveBindAddress(bind_option, &wanted, &error)) {
      LogInfo("%s\n", error.c_str());
      return 2;
    }
    bind_ip = wanted.text;
    bind_source = wanted.source;
  }

#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    LogInfo("WSAStartup failed\n");
    return 1;
  }
#endif

  // State and configuration live in the data directory (beside the executable
  // by default).
  {
    std::string exe;
#ifdef _WIN32
    char path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameA(nullptr, path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) exe.assign(path, len);
#endif
    if (exe.empty() && argc >= 1 && argv[0]) exe = argv[0];
    size_t slash = exe.find_last_of("\\/");
    const std::string exe_dir = slash == std::string::npos ? std::string() : exe.substr(0, slash + 1);
    if (data_dir_option) {
      std::string dir = data_dir_option;
      if (dir.empty()) {
        LogInfo("--data-dir needs a directory (see --help)\n");
        return 2;
      }
      if (dir.back() != '/' && dir.back() != '\\') dir += '/';
      std::error_code ec;
      fs::create_directories(fs::path(dir), ec);
      if (ec || !fs::is_directory(fs::path(dir), ec)) {
        LogInfo("--data-dir %s: cannot use directory (%s)\n", dir.c_str(),
                ec ? ec.message().c_str() : "not a directory");
        return 1;
      }
      g_dir = dir;
    } else {
      g_dir = exe_dir;
    }
    g_state_path = g_dir + "relay_state.txt";
  }
  g_started_unix = static_cast<int64_t>(std::time(nullptr));
  InstallSignalHandlers();
  g_relay_port = port;
  if (!LoadIdentity(true)) return 1;
  bool state_loaded = false;
  uint32_t next_vip = g_vip_first;
  if (!PrepareState(&state_loaded, &next_vip)) return 1;
  VipBlock current_block = PlanVipBlock(next_vip);
  if (!SaveState(current_block.after)) {
    LogInfo("cannot reserve a virtual address block in %s\n", g_state_path.c_str());
    return 1;
  }
  next_vip = current_block.after;
  StateWriter state_writer;
  state_writer.Start();
  VipBlock pending_block, ahead_block;
  bool pending_valid = false, ahead_valid = false;
  uint64_t vip_pending_seq = 0;
  uint32_t pending_value = 0;
  int64_t vip_retry_after = 0;

  // Resolve the bind address. Aliases for "all interfaces" map to INADDR_ANY;
  // anything else must be a valid local IPv4. Bad input -> warn + fall back to
  // all interfaces rather than refuse to boot.
  uint32_t bind_net;  // network byte order
  const bool any = bind_ip.empty() || bind_ip == "0.0.0.0" || bind_ip == "any" ||
                   bind_ip == "all" || bind_ip == "*";
  if (any) {
    bind_net = htonl(INADDR_ANY);
    bind_ip = "0.0.0.0";
  } else {
    in_addr parsed{};
    if (inet_pton(AF_INET, bind_ip.c_str(), &parsed) == 1) {
      bind_net = parsed.s_addr;
    } else {
      LogInfo("invalid bind IP \"%s\" -- listening on all interfaces instead\n",
              bind_ip.c_str());
      bind_net = htonl(INADDR_ANY);
      bind_ip = "0.0.0.0";
    }
  }

  socket_t sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock == INVALID_SOCKET) {
    LogInfo("socket failed\n");
    return 1;
  }

  // Big socket buffers: a burst of game packets must not overflow the kernel
  // queue (overflow = silently dropped datagrams = desync). 4 MB each way.
  int bufsz = 4 * 1024 * 1024;
#ifdef __linux__
  // Without CAP_NET_ADMIN the kernel silently caps SO_RCVBUF / SO_SNDBUF at
  // net.core.rmem_max / wmem_max (about 208 KB by default). The FORCE options
  // lift that cap; when they are refused, the plain options are used.
  if (setsockopt(sock, SOL_SOCKET, SO_RCVBUFFORCE, &bufsz, sizeof(bufsz)) != 0)
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz));
  if (setsockopt(sock, SOL_SOCKET, SO_SNDBUFFORCE, &bufsz, sizeof(bufsz)) != 0)
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz));
#else
  setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufsz), sizeof(bufsz));
  setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufsz), sizeof(bufsz));
#endif
  {
    int got_rcv = 0, got_snd = 0;
    socklen_t gl = sizeof(got_rcv);
    getsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&got_rcv), &gl);
    gl = sizeof(got_snd);
    getsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&got_snd), &gl);
    LogInfo("socket buffers granted: receive %d bytes, send %d bytes (asked for %d each)\n", got_rcv,
            got_snd, bufsz);
    if (got_rcv > 0 && got_rcv < bufsz / 2)
      LogInfo("note: the receive buffer is much smaller than asked: a burst of game packets can "
              "overflow it. Raise net.core.rmem_max and net.core.wmem_max, or run with "
              "CAP_NET_ADMIN\n");
  }

#ifdef _WIN32
  // Stop a relayed peer's ICMP port-unreachable from making the NEXT recvfrom
  // fail with WSAECONNRESET (which would otherwise look like a dead socket and
  // cost us packets). Standard Windows UDP-server fix.
  {
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(sock, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
  }
#endif

  sockaddr_in bind_addr{};
  bind_addr.sin_family = AF_INET;
  bind_addr.sin_port = htons(port);
  bind_addr.sin_addr.s_addr = bind_net;
  if (bind(sock, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
    LogInfo("bind %s failed (err %d) -- port in use, or that IP is not a local adapter?\n",
            (bind_ip + ":" + std::to_string(port)).c_str(), LARECOMP_LASTERR);
    return 1;
  }
#ifdef _WIN32
  u_long nonblock = 1;
  ioctlsocket(sock, FIONBIO, &nonblock);
#else
  fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
#endif
  LogInfo("relay v6 (2026-11-16): identity by game session id, rooms by game traffic, server browser, "
          "nick check, address proof, traffic budgets, lobby chat | version %s\n", kServerVersion);
  LogInfo("matchmaker+relay listening on %s\n", (bind_ip + ":" + std::to_string(port)).c_str());
  LogInfo("bind: %s%s, from %s\n", bind_ip.c_str(),
          bind_net == htonl(INADDR_ANY) ? " (every interface)" : (ntohl(bind_net) >> 24) == 127 ? " (this machine only)" : "",
          bind_source.c_str());
  if (bind_net != htonl(INADDR_ANY) && (ntohl(bind_net) >> 24) != 127)
    LogInfo("note: the relay's HTTP side (mods, the token-gated dashboard; TCP %u) still listens on every interface, as before: "
            "only a 127.x address pins it\n", unsigned(port) + 1u);

  if (!larecomp::online::LoadOrCreateAdminKey(fs::path(g_dir) / "relay_admin.key", g_token)) {
    LogInfo("cannot securely load relay admin key at %srelay_admin.key; refusing to start\n", g_dir.c_str());
    LARECOMP_CLOSESOCK(sock);
    return 1;
  }
  {
    std::random_device rd;
    for (uint8_t& b : g_secret) b = static_cast<uint8_t>(rd());
  }
  // The first manifest is built here, so the first details answer already
  // counts the mods (hashing ~300 MB takes a second or two, once); later
  // rebuilds run on their own thread.
  RefreshMods(true);
  std::thread mods_thread([] {
    ModsLoop();
    g_mods_stopped.store(true);
  });
  // Names a player may address this relay by in a nick proof, besides the
  // operator's (Identity::id_names): this machine's own IPs on the relay port.
  std::vector<std::string> local_names;
  {
    namespace ident = larecomp::identity;
    local_names.push_back(ident::CanonicalRelayName("127.0.0.1", port));
    local_names.push_back(ident::CanonicalRelayName("localhost", port));
    if (bind_ip != "0.0.0.0") {
      local_names.push_back(ident::CanonicalRelayName(bind_ip, port));
    } else {
      char host[256] = {};
      addrinfo hints{};
      hints.ai_family = AF_INET;
      addrinfo* res = nullptr;
      if (gethostname(host, sizeof(host) - 1) == 0 && getaddrinfo(host, nullptr, &hints, &res) == 0) {
        for (addrinfo* r = res; r; r = r->ai_next) {
          char ip[64];
          IpToStr(reinterpret_cast<sockaddr_in*>(r->ai_addr)->sin_addr.s_addr, ip, sizeof(ip));
          local_names.push_back(ident::CanonicalRelayName(ip, port));
        }
        freeaddrinfo(res);
      }
    }
  }
  // Nick check: (source ip, normalized nick) -> admitted until (ms). A
  // register with a gamertag is only taken from an ip that proved it.
  std::map<std::pair<uint32_t, std::string>, int64_t> admitted;
  // The key that proved each of them: the player's friend id.
  std::map<std::pair<uint32_t, std::string>, Proof> proven;
  larecomp::friends::Service friends;
  // Grace: game session id -> first seen (ms). Per session, not per name: the
  // SDK's probe always says "Player", and every launch is a new session. Kept
  // an hour, so a session dropped for no proof gets no second grace; at most
  // kGraceSessionsPerIpPerMin new ones per ip.
  std::unordered_map<uint64_t, int64_t> grace_start;
  std::unordered_map<uint32_t, std::pair<int64_t, int>> grace_rate;  // ip -> {minute, count}
  constexpr int kGraceSessionsPerIpPerMin = 6;
  constexpr int64_t kGraceMemoryMs = 3600 * 1000;
  int64_t last_refusal_log = 0;
  auto challenge_nonce = [&](uint32_t net_ip, int64_t epoch, uint8_t (&out)[16]) {
    uint8_t msg[12];
    std::memcpy(msg, &net_ip, 4);
    std::memcpy(msg + 4, &epoch, 8);
    crypto_blake2b_keyed(out, 16, g_secret, sizeof(g_secret), msg, sizeof(msg));
  };
  int64_t last_identity_load = NowMs();
  // Per-source budget for the identity queries: ip -> {second, count}.
  std::unordered_map<uint32_t, std::pair<int64_t, int>> identity_rate;
  int64_t stateless_sec = 0;
  int stateless_n = 0;
  // True when this second already held its share of stateless answers.
  auto stateless_over = [&](int64_t sec) {
    if (stateless_sec != sec) {
      stateless_sec = sec;
      stateless_n = 0;
    }
#ifdef LARECOMP_RELAY_TESTING
    const int cap = g_test_stateless_cap.load(std::memory_order_relaxed);
#else
    const int cap = kStatelessAnswersPerSec;
#endif
    return ++stateless_n > cap;
  };
  // Browser target hints: source ip (network order) -> {host vip, expiry ms}.
  // The next host list sent to that ip starts with that host.
  std::unordered_map<uint32_t, std::pair<uint32_t, int64_t>> target_hints;
  LogInfo("vip allocator: next %s (range %s - %s, %s %s)\n", VipStr(next_vip).c_str(),
          VipStr(g_vip_first).c_str(), VipStr(g_vip_last).c_str(),
          state_loaded ? "resumed from" : "new state file", g_state_path.c_str());

  std::unordered_map<uint64_t, Peer> peers;            // key = client session id
  std::unordered_map<uint64_t, uint64_t> addr_to_sid;  // control addr key -> session id
  std::unordered_map<uint32_t, uint64_t> vip_to_sid;   // virtual ip -> session id
  std::unordered_map<uint32_t, int> peers_by_ip;       // network-order ip -> live peers
  // Game-data links (unicast off the discovery port), undirected:
  // key = LinkKey(vip a, vip b). Rooms are built from these.
  std::unordered_map<uint64_t, GameLink> links;
  // Host <-> finder pairs that may reach each other with in-game broadcasts
  // after a LAN search answer: sender vip -> neighbour vip -> expiry (ms).
  std::unordered_map<uint32_t, std::unordered_map<uint32_t, int64_t>> lan_reach;
  // Room members, indexed by room id so an in-room broadcast walks only its
  // sender's room. recompute_rooms() rebuilds it (the source of truth for a
  // split); insert/remove/merge keep it current between recomputes.
  std::unordered_map<uint32_t, std::vector<Peer*>> room_members;
  // Advertised hosts (by vip) plus hosts inside the 15 s grace after one
  // is_host=0 heartbeat. store_session() and remove_peer() keep it current;
  // recompute_rooms() rebuilds it with room_members() so no entry stays stale.
  std::unordered_set<uint32_t> host_peers;
  auto add_room_member = [&](Peer* p) { room_members[p->room].push_back(p); };
  auto remove_room_member = [&](Peer* p) {
    auto it = room_members.find(p->room);
    if (it == room_members.end()) {
#ifdef LARECOMP_RELAY_INDEX_CHECKS
      g_test_index_errors.fetch_add(1, std::memory_order_relaxed);
#endif
      return;
    }
    auto& members = it->second;
    if (std::find(members.begin(), members.end(), p) == members.end()) {
#ifdef LARECOMP_RELAY_INDEX_CHECKS
      g_test_index_errors.fetch_add(1, std::memory_order_relaxed);
#endif
      return;
    }
    members.erase(std::remove(members.begin(), members.end(), p), members.end());
    if (members.empty()) room_members.erase(it);
  };
#ifdef LARECOMP_RELAY_INDEX_CHECKS
  auto check_indices = [&]() {
    std::unordered_map<const Peer*, uint32_t> live;
    for (const auto& kv : peers) live.emplace(&kv.second, kv.second.room);
    std::unordered_set<const Peer*> seen;
    size_t total = 0;
    for (const auto& kv : room_members) {
      for (Peer* p : kv.second) {
        ++total;
        auto lit = live.find(p);
        if (lit == live.end() || lit->second != kv.first || !seen.insert(p).second)
          g_test_index_errors.fetch_add(1, std::memory_order_relaxed);
      }
    }
    if (total != peers.size()) g_test_index_errors.fetch_add(1, std::memory_order_relaxed);
    for (uint32_t vip : host_peers) {
      auto vs = vip_to_sid.find(vip);
      if (vs == vip_to_sid.end() || peers.find(vs->second) == peers.end())
        g_test_index_errors.fetch_add(1, std::memory_order_relaxed);
    }
    for (const auto& kv : peers) {
      const Peer& p = kv.second;
      if ((p.info.is_host || p.host_grace_until_ms > 0) && !host_peers.count(p.virtual_ip))
        g_test_index_errors.fetch_add(1, std::memory_order_relaxed);
    }
  };
#endif
  std::unordered_set<uint64_t> seen_flows;             // FLOW-DIAG: unique (src,dst,port) logged once
  int64_t last_sweep = NowMs();
  bool bans_changed = false;
  int64_t bans_save_ms = 0;  // no try before this, after one that failed
  uint64_t rx_packets = 0, relayed = 0, send_fails = 0;
  uint64_t bytes_in = 0, bytes_out = 0;  // relayed payload bytes, whole run
  uint64_t drops_unknown_src = 0, drops_unknown_dst = 0;
  int64_t last_unknown_log = 0;
  // Datagrams read from the socket and waiting to be handled. The loop reads
  // what the kernel holds before it forwards, so a burst of arrivals cannot
  // overflow the socket buffer while earlier packets are still being sent on.
  // First in, first out: packets are handled in the order they arrived.
  constexpr size_t kRxSlots = 1024;
  constexpr size_t kRxSlotBytes = 2048;  // protocol datagrams stay under ~1.5 KB
  constexpr int kRxRefillEvery = 32;
  struct RxSlot {
    sockaddr_in src{};
    int n = 0;
  };
  std::vector<RxSlot> rx_meta(kRxSlots);
  std::vector<uint8_t> rx_data(kRxSlots * kRxSlotBytes);
  size_t rx_head = 0, rx_count = 0;
  uint8_t* rbuf = rx_data.data();
  auto rx_fill = [&]() {
    while (rx_count < kRxSlots) {
      const size_t at = (rx_head + rx_count) % kRxSlots;
      RxSlot& slot = rx_meta[at];
      socklen_t src_len = sizeof(slot.src);
      const int got = recvfrom(sock, reinterpret_cast<char*>(rx_data.data() + at * kRxSlotBytes),
                               kRxSlotBytes, 0, reinterpret_cast<sockaddr*>(&slot.src), &src_len);
      if (got < 0) break;  // EWOULDBLOCK / WSAEWOULDBLOCK -> queue empty
      slot.n = got;
      ++rx_count;
    }
  };
  int last_logged_peers = -1;
  int last_logged_hosts = -1;
  int last_logged_active = -1;

  // Admin panel state -- owned by this (relay) thread. The HTTP thread only
  // pushes commands into g_cmds; we drain them here.
  std::unordered_set<uint32_t> banned_ips;           // network-order IPs, blocked
  std::unordered_map<uint32_t, int64_t> kick_until;  // ip -> cooldown end (ms)
  std::vector<PlayerBan> player_bans;
  if (!LoadBansFile(BansPath(), banned_ips, &player_bans))
    LogInfo("WARNING cannot read relay bans file %s\n", BansPath().c_str());
  if (!banned_ips.empty() || !player_bans.empty())
    LogInfo("bans: %zu loaded from %s\n", banned_ips.size() + player_bans.size(), BansPath().c_str());
  // Players the owner sent away for a while.
  struct PlayerKick {
    uint32_t id = 0;
    larecomp::vote::Who who;
    int64_t until_ms = 0;
    std::string nick;  // as typed, for the panel
  };
  std::vector<PlayerKick> player_kicks;
  // A game shows a notice once per number, so a new run must not repeat them.
  uint32_t next_notice_id = static_cast<uint32_t>(std::time(nullptr));
  for (PlayerBan& ban : player_bans) ban.id = ++next_notice_id;
  const uint32_t address_notice_id = ++next_notice_id;
  // The votes to kick of every room (vote_kick.h).
  larecomp::vote::Book votes;
  votes.Seed(static_cast<uint32_t>(std::time(nullptr)));
  larecomp::market::Book market;  // the cars players sell each other (car_market.h)
  market.Seed(static_cast<uint32_t>(std::time(nullptr)));
  std::unordered_map<uint32_t, int64_t> voted_out_next;  // kick id -> next notice to its target
  // Observed game-traffic edges for the topology graph: key=(src_vip<<32|dst_vip),
  // value=last_seen_ms. Discovery (port 1001) is excluded -- only real per-peer
  // game data, so the graph shows star (bug) vs full mesh (ok).
  std::unordered_map<uint64_t, int64_t> flow_edges;
  // Relayed-packet budget shared by all the peers behind one address (network
  // order ip), and the budget for every broadcast copy the relay sends.
  std::unordered_map<uint32_t, Bucket> ip_budget;
  Bucket fanout_budget;
  int64_t start_ms = NowMs();
  int64_t last_ping = start_ms;
  int64_t last_json = start_ms;
  int64_t last_rooms = start_ms;
  // Ping tokens are what proves an address receives our packets, so they must
  // not be guessable.
  std::mt19937_64 rng;
  {
    std::random_device rd;
    std::seed_seq seq{rd(), rd(), rd(), rd(), rd(), rd(), rd(), rd()};
    rng.seed(seq);
  }
  auto fresh_token = [&]() -> uint64_t {
    uint64_t t = 0;
    while (t == 0) t = rng();  // 0 is a peer's "no probe outstanding"
    return t;
  };
  // Relay budgets, copied from the identity config whenever it is (re)loaded.
  int lim_class[kClassCount] = {};
  SearchRouting search_routing = SearchRouting::kAll;
  std::unordered_map<uint32_t, std::vector<uint64_t>> vote_members;
  int64_t vote_refresh_due = 0;
  bool votes_enabled = false;
  bool accepts_version_one = false;
  size_t version_one_peers = 0;
  auto small_rooms = [&] { return accepts_version_one || version_one_peers != 0; };
  auto room_limit = [&](uint8_t maximum) -> uint8_t {
    return small_rooms() && (!maximum || maximum > 16) ? 16 : maximum;
  };
  auto read_limits = [&]() {
    std::lock_guard<std::mutex> lk(g_ident_mtx);
    votes_enabled = g_ident.online_version_min >= 3;
    if (!votes_enabled) {
      votes.CancelBallots();
      market.Clear();
      for (auto& entry : peers) entry.second.votes_until = 0;
    }
    accepts_version_one = g_ident.online_version_min <= 1;
    lim_class[kClassAll] = g_ident.limit_peer_pps;
    lim_class[kClassDiscovery] = g_ident.limit_discovery_pps;
    lim_class[kClassUnanswered] = g_ident.limit_unanswered_pps;
    lim_class[kClassIp] = g_ident.limit_ip_pps;
    lim_class[kClassFanout] = g_ident.limit_fanout_pps;
    search_routing = g_ident.search_routing;
    g_search_routing_mode.store(static_cast<int>(search_routing), std::memory_order_relaxed);
  };
  read_limits();
  uint64_t drops_rate = 0;
  // Address proof, moves and replacements (see Pending / MoveProbe / Replaced).
  std::unordered_map<uint64_t, Pending> pending;        // key = KeyOf(addr)
  std::unordered_map<uint32_t, IpPending> pending_by_ip;  // network-order ip -> its entries
  PendingOrder pending_order;                           // every entry, oldest first
  uint64_t pending_seq = 0;
  std::unordered_map<uint64_t, MoveProbe> moves;        // key = session id
  std::unordered_map<uint64_t, int64_t> move_refused;   // KeyOf(addr) -> ignored until (ms)
  std::unordered_map<uint64_t, Replaced> replaced;      // KeyOf(addr) -> the game it carried before
  std::unordered_map<uint64_t, std::pair<uint64_t, int64_t>> contested;  // KeyOf(addr) -> {sid, until}
  // Directed game-data traffic: key = (src vip << 32) | dst vip, value = last
  // packet (ms). A pair is linked only when both directions are live.
  std::unordered_map<uint64_t, int64_t> dir_seen;
  // One-way broadcast reach: broadcaster vip -> receiver vip -> expiry (ms).
  // Given to a peer toward someone who unicasts it unanswered.
  std::unordered_map<uint32_t, std::unordered_map<uint32_t, int64_t>> bcast_reach;
  int64_t last_pending_cap_log = 0, last_peer_cap_log = 0, last_incumbent_log = 0,
          last_move_refused_log = 0, last_ip_cap_log = 0, last_version_refusal_log = 0;
  const size_t http_per_ip = g_http_per_ip;
  std::thread http_thread([port, bind_net, http_per_ip] {
    HttpServer(static_cast<uint16_t>(port + 1), bind_net, http_per_ip);
    g_http_stopped.store(true);
  });
  std::thread announce_thread([port, bind_net] {
    AnnounceLoop(port, bind_net);
    g_announce_stopped.store(true);
  });

  auto send_to = [&](const void* data, int len, const sockaddr_in& dst) {
    int s = sendto(sock, reinterpret_cast<const char*>(data), len, larecomp::online::SendFlags(),
                   reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    if (s == SOCKET_ERROR)
      ++send_fails;
    else
      ++relayed;
  };

  // Reserve the next block of vips in the state file on the writer thread.
  auto queue_ahead_vip_block = [&]() {
    if (pending_valid || ahead_valid) return;
    VipBlock nb = PlanVipBlock(current_block.after);
    if (nb.start == current_block.start && nb.after == current_block.start) return;  // one block spans the range
    pending_block = nb;
    pending_value = nb.after;
    pending_valid = true;
    vip_pending_seq = state_writer.Request(pending_value);
  };
  auto poll_vip_blocks = [&](int64_t now) {
    if (pending_valid) {
      uint32_t value = 0;
      bool ok = false;
      if (state_writer.Poll(vip_pending_seq, &value, &ok)) {
        pending_valid = false;
        if (ok) {
          ahead_block = pending_block;
          ahead_block.pos = ahead_block.start;
          ahead_valid = true;
          next_vip = value;
          vip_retry_after = 0;
        } else {
          LogInfo("ERROR cannot reserve relay virtual address block in %s\n", g_state_path.c_str());
          vip_retry_after = now + 5000;
        }
      }
    }
    if (current_block.pos > current_block.end && ahead_valid) {
      current_block = ahead_block;
      ahead_valid = false;
    }
    const bool whole = current_block.start == current_block.after;
    if (!pending_valid && !ahead_valid && !whole && now >= vip_retry_after) queue_ahead_vip_block();
  };

  // Next fresh vip. Addresses come from the block already reserved in the
  // state file, so handing one out never waits on a disk flush; anything a
  // live peer holds is skipped.
  auto alloc_vip = [&]() -> uint32_t {
    poll_vip_blocks(NowMs());
    const uint32_t span = g_vip_last - g_vip_first + 1;
    for (uint32_t tries = 0; tries < span; ++tries) {
      if (current_block.pos > current_block.end) {
        poll_vip_blocks(NowMs());
        if (current_block.pos > current_block.end) {
          if (current_block.start == current_block.after)
            current_block.pos = current_block.start;  // single block wraps over the range
          else
            return 0;
        }
      }
      uint32_t v = current_block.pos++;
      if (!VipAllocatable(v) || !VipInConfiguredRange(v) || vip_to_sid.count(v)) continue;
      return v;
    }
    return 0;
  };

  auto remove_peer = [&](uint64_t sid, const char* why) {
    auto it = peers.find(sid);
    if (it == peers.end()) return;
    Peer& p = it->second;
    LogInfo("peer %s gt=\"%s\" %s\n", VipStr(p.virtual_ip).c_str(),
            Safe(p.info.gamertag).c_str(), why);
    for (auto& entry : peers)
      std::erase_if(entry.second.early, [sid](const auto& line) { return line.sender == sid; });
    vote_refresh_due = 0;
    DropEdges(links, p.virtual_ip);
    DropEdges(dir_seen, p.virtual_ip);
    DropEdges(flow_edges, p.virtual_ip);
    for (auto* reach : {&lan_reach, &bcast_reach}) {
      reach->erase(p.virtual_ip);
      for (auto& entry : *reach) entry.second.erase(p.virtual_ip);
    }
    remove_room_member(&p);
    host_peers.erase(p.virtual_ip);
    auto a = addr_to_sid.find(KeyOf(p.addr));
    if (a != addr_to_sid.end() && a->second == sid) addr_to_sid.erase(a);
    auto v = vip_to_sid.find(p.virtual_ip);
    if (v != vip_to_sid.end() && v->second == sid) vip_to_sid.erase(v);
    auto ipc = peers_by_ip.find(p.addr.sin_addr.s_addr);
    if (ipc != peers_by_ip.end() && --ipc->second <= 0) peers_by_ip.erase(ipc);
    moves.erase(sid);  // a move claim for a peer that is gone starts over as a new peer
    if (p.version_one) --version_one_peers;
    peers.erase(it);
#ifdef LARECOMP_RELAY_INDEX_CHECKS
    check_indices();
    g_test_last_removed_sid.store(sid, std::memory_order_relaxed);
    g_test_removed_count.fetch_add(1, std::memory_order_relaxed);
#endif
  };

  auto send_ping = [&](uint64_t token, const sockaddr_in& dst) {
    PingMsg pm{};
    pm.hdr.magic = kMagic;
    pm.hdr.version = kProtocolVersion;
    pm.hdr.type = static_cast<uint8_t>(MsgType::kPing);
    pm.token = token;
    sendto(sock, reinterpret_cast<const char*>(&pm), sizeof(pm), larecomp::online::SendFlags(),
           reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
  };

  auto send_ack = [&](const Peer& p, const sockaddr_in& dst) {
    RegisterMsg ack{};
    ack.hdr.magic = kMagic;
    ack.hdr.version = kProtocolVersion;
    ack.hdr.type = static_cast<uint8_t>(MsgType::kRegisterAck);
    ack.session = p.info;
    StripReservedSessionProps(ack.session);
    send_to(&ack, static_cast<int>(sizeof(ack)), dst);
  };

  // Stores a register's session in its peer, as every accepted register does.
  auto store_session = [&](Peer& p, const SessionInfo& s, const sockaddr_in& src, int64_t now) {
    const bool was_host = p.info.is_host != 0;
    if (SessionOnlineVersion(s) != p.registered_version) p.votes_until = 0;
    p.info = s;
    p.info.host_ip = src.sin_addr.s_addr;
    p.info.virtual_ip = p.virtual_ip;
    p.last_hb_ms = now;
    const bool is_host = p.info.is_host != 0;
    if (is_host) {
      host_peers.insert(p.virtual_ip);
      p.host_grace_until_ms = 0;
    } else if (was_host) {
      // One stray heartbeat without is_host must not remove a live host from
      // searches at once; keep it through the grace, without refreshing on
      // further false heartbeats.
      if (p.host_grace_until_ms == 0 && host_peers.count(p.virtual_ip))
        p.host_grace_until_ms = now + HostGraceMs();
    }
#ifdef LARECOMP_RELAY_INDEX_CHECKS
    check_indices();
#endif
  };

  auto erase_pending = [&](std::unordered_map<uint64_t, Pending>::iterator it) {
    const uint32_t ip = static_cast<uint32_t>(it->first >> 16);
    auto c = pending_by_ip.find(ip);
    if (c != pending_by_ip.end() && --c->second.live <= 0) pending_by_ip.erase(c);
    return pending.erase(it);
  };

  // Drops what is no longer pending from the front of an arrival order, so
  // the front is the oldest entry still waiting.
  auto trim_order = [&](PendingOrder& order) {
    while (!order.empty()) {
      auto p = pending.find(order.front().first);
      if (p != pending.end() && p->second.seq == order.front().second) break;
      order.pop_front();
    }
  };

  auto peer_by_addr = [&](const sockaddr_in& a) -> Peer* {
    auto it = addr_to_sid.find(KeyOf(a));
    if (it == addr_to_sid.end()) return nullptr;
    auto p = peers.find(it->second);
    return p == peers.end() ? nullptr : &p->second;
  };

  // Register / heartbeat from an address that is either unknown or already
  // this session's: find the peer by its session id, or create it -- adopting
  // the vip it already carries when it has one. A session id seen at a new
  // address does not move there yet: its old address is pinged first (see
  // MoveProbe). nullptr = no peer now (move pending, or the table is full).
  auto identify = [&](const sockaddr_in& src, const SessionInfo& s, bool is_register,
                      int64_t now) -> Peer* {
    const uint64_t akey = KeyOf(src);
    // A client that sends no session id is identified by its address, as before.
    const uint64_t sid = s.session_id ? s.session_id : (0x8000000000000000ull | akey);

    auto a = addr_to_sid.find(akey);
    if (a != addr_to_sid.end() && a->second != sid) return nullptr;  // callers handle that case

    auto it = peers.find(sid);
    if (it != peers.end()) {
      Peer& p = it->second;
      if (KeyOf(p.addr) != akey) {
        // Session ids are public (hosts list theirs), so this may be someone
        // else posing as this game: move only if the old address goes quiet.
        if (moves.count(sid)) return nullptr;  // one claim at a time
        MoveProbe mp;
        mp.new_addr = src;
        mp.info = s;
        mp.is_register = is_register;
        mp.start_ms = now;
        mp.probes = 1;
        p.ping_token = fresh_token();
        p.ping_sent_ms = now;
        send_ping(p.ping_token, p.addr);
        moves.emplace(sid, mp);
        return nullptr;
      }
      p.last_seen_ms = now;
      return &p;
    }

    if (peers.size() >= kMaxPeers) {
      if (now - last_peer_cap_log >= 2000) {
        last_peer_cap_log = now;
        LogInfo("REFUSED gt=\"%s\" from %s: peer table full (%zu)\n", Safe(s.gamertag).c_str(),
                AddrStr(src).c_str(), peers.size());
      }
      return nullptr;
    }
    {
      int max_per_ip = 128;
      {
        std::lock_guard<std::mutex> lk(g_ident_mtx);
        max_per_ip = g_ident.max_peers_per_ip;
      }
      auto ipc = peers_by_ip.find(src.sin_addr.s_addr);
      if (ipc != peers_by_ip.end() && ipc->second >= max_per_ip) {
        // Make room for the newcomer by dropping the longest-connected peer of
        // this address that never relayed a packet. A player (relayed
        // packets, an advertised host, or a room with others) is never dropped,
        // and neither is a peer that connected a moment ago.
        uint64_t victim = 0;
        int64_t victim_since = 0;
        for (const auto& kv : peers) {
          const Peer& q = kv.second;
          if (q.addr.sin_addr.s_addr != src.sin_addr.s_addr) continue;
          if (q.rx_pkts != 0 || q.info.is_host || now - q.connect_ms < EvictMinAgeMs()) continue;
          if (moves.count(kv.first)) continue;
          auto rm = room_members.find(q.room);
          if (rm != room_members.end() && rm->second.size() > 1) continue;
          if (victim == 0 || q.connect_ms < victim_since) {
            victim = kv.first;
            victim_since = q.connect_ms;
          }
        }
        if (victim == 0) {
          if (now - last_ip_cap_log >= 2000) {
            last_ip_cap_log = now;
            LogInfo("REFUSED gt=\"%s\" from %s: address peer cap reached (%d)\n",
                    Safe(s.gamertag).c_str(), AddrStr(src).c_str(), max_per_ip);
          }
          return nullptr;
        }
#ifdef LARECOMP_RELAY_TESTING
        g_test_evictions.fetch_add(1, std::memory_order_relaxed);
#endif
        remove_peer(victim, "address peer cap reached: idle peer dropped for a newcomer");
      }
    }

    Peer p;
    p.addr = src;
    p.sid = sid;
    p.connect_ms = now;
    p.last_seen_ms = now;
    const uint32_t claimed = s.virtual_ip;
    if (claimed != 0 && VipInConfiguredRange(claimed) && claimed < next_vip &&
        !vip_to_sid.count(claimed)) {
      // The game has this vip cached in its own address since it booted; any
      // other one would strand it. Seen after a relay restart or an outage
      // longer than the peer timeout.
      p.virtual_ip = claimed;
      LogInfo("peer %s gt=\"%s\" from %s: re-adopted its vip\n", VipStr(claimed).c_str(),
              Safe(s.gamertag).c_str(), AddrStr(src).c_str());
    } else {
      if (claimed != 0) {
        const char* why = vip_to_sid.count(claimed) ? "held by another game" : "not reserved by this relay";
        LogInfo("WARNING peer gt=\"%s\" from %s claims vip %s, which is %s; giving it a new one "
                "(that game must be restarted to play)\n",
                Safe(s.gamertag).c_str(), AddrStr(src).c_str(), VipStr(claimed).c_str(),
                why);
      }
      p.virtual_ip = alloc_vip();
      if (!p.virtual_ip) return nullptr;
      LogInfo("new peer %s  vip=%s\n", AddrStr(src).c_str(), VipStr(p.virtual_ip).c_str());
    }
    p.registered_version = SessionOnlineVersion(s);
    p.version_one = p.registered_version == 1;
    p.room = p.virtual_ip;
    p.together = p.virtual_ip;
    auto inserted = peers.emplace(sid, p);
    if (!inserted.second) return &inserted.first->second;
    bool vip_added = false, addr_added = false, ip_added = false, room_added = false;
    try {
#ifdef LARECOMP_RELAY_TESTING
      if (g_test_peer_hook) g_test_peer_hook();
#endif
      vip_to_sid[p.virtual_ip] = sid;
      vip_added = true;
      addr_to_sid[akey] = sid;
      addr_added = true;
      ++peers_by_ip[src.sin_addr.s_addr];
      ip_added = true;
      add_room_member(&inserted.first->second);
      room_added = true;
    } catch (...) {
      if (room_added) remove_room_member(&inserted.first->second);
      if (ip_added) {
        auto ipc = peers_by_ip.find(src.sin_addr.s_addr);
        if (ipc != peers_by_ip.end() && --ipc->second <= 0) peers_by_ip.erase(ipc);
      }
      if (addr_added) {
        auto a = addr_to_sid.find(akey);
        if (a != addr_to_sid.end() && a->second == sid) addr_to_sid.erase(a);
      }
      if (vip_added) {
        auto v = vip_to_sid.find(p.virtual_ip);
        if (v != vip_to_sid.end() && v->second == sid) vip_to_sid.erase(v);
      }
      peers.erase(inserted.first);
      throw;
    }
    if (p.version_one) ++version_one_peers;
    return &inserted.first->second;
  };

  // A new session must be within the configured online version range. An
  // existing peer keeps its place across reloads and heartbeats. Missing
  // numbers count as the baseline.
  auto version_allowed = [&](const sockaddr_in& src, const SessionInfo& s, int64_t now) -> bool {
    const uint64_t akey = KeyOf(src);
    const uint64_t sid = s.session_id ? s.session_id : (0x8000000000000000ull | akey);
    if (peers.find(sid) != peers.end()) return true;
    larecomp::online_version::Range range;
    {
      std::lock_guard<std::mutex> lk(g_ident_mtx);
      range.min = g_ident.online_version_min;
      range.max = g_ident.online_version_max;
      range.known = true;
    }
    const uint32_t version = SessionOnlineVersion(s);
    const larecomp::online_version::Fit fit = larecomp::online_version::Compare(version, range);
    if (larecomp::online_version::IsCompatible(fit)) return true;
    g_status_version_refused.fetch_add(1);
    if (now - last_version_refusal_log >= 2000) {
      last_version_refusal_log = now;
      LogInfo("REFUSED gt=\"%s\" from %s: online version %u outside %u..%u\n",
              Safe(s.gamertag).c_str(), AddrStr(src).c_str(), version, range.min, range.max);
    }
    return false;
  };

  auto tell = [&](const auto& body, const sockaddr_in& dst) {
    uint8_t out[sizeof(MsgHeader) + sizeof(body)];
    MsgHeader h{};
    h.magic = kMagic;
    h.version = kProtocolVersion;
    h.type = larecomp::vote::kFromRelay;
    std::memcpy(out, &h, sizeof(h));
    std::memcpy(out + sizeof(h), &body, sizeof(body));
    send_to(out, static_cast<int>(sizeof(out)), dst);
  };
  auto notice = [&](larecomp::vote::Reason reason, uint32_t id, int64_t left_ms, const sockaddr_in& dst) {
    larecomp::vote::NoticeTell body;
    body.id = id;
    body.reason = static_cast<uint8_t>(reason);
    body.left_sec = left_ms > 0 ? static_cast<uint32_t>((left_ms + 999) / 1000) : 0;
    tell(body, dst);
  };

  auto who_of = [&](const sockaddr_in& src, const SessionInfo& s, uint64_t sid, int64_t now) {
    namespace ident = larecomp::identity;
    larecomp::vote::Who who;
    who.sid = sid;
    who.ip = src.sin_addr.s_addr;
    who.nick = ident::NormalizeNick(ident::NickFromField(s.gamertag, sizeof(s.gamertag)));
    const std::pair<uint32_t, std::string> at{who.ip, who.nick};
    const auto ad = admitted.find(at);
    const auto key = proven.find(at);
    if (ad != admitted.end() && ad->second >= now && key != proven.end()) {
      who.has_key = true;
      std::copy(key->second.id.begin(), key->second.id.end(), who.key.begin());
    }
    return who;
  };

  // Sent away by the owner: true, and the player is told why.
  auto shut_out = [&](const larecomp::vote::Who& who, const sockaddr_in& src, int64_t now) {
    const PlayerBan* by_address = nullptr;
    for (const PlayerBan& ban : player_bans) {
      if (ban.has_key && who.has_key && std::equal(who.key.begin(), who.key.end(), ban.key.begin())) {
        notice(larecomp::vote::Reason::kRelayBan, ban.id, 0, src);
        return true;
      }
      if (ban.ip_net == who.ip && ban.AddressLeftMs() &&
          (!by_address || ban.ip_until > by_address->ip_until))
        by_address = &ban;
    }
    if (by_address) {
      notice(larecomp::vote::Reason::kRelayBan, by_address->id, by_address->AddressLeftMs(), src);
      return true;
    }
    for (const PlayerKick& kick : player_kicks) {
      if (now >= kick.until_ms || !larecomp::vote::SamePerson(kick.who, who)) continue;
      notice(larecomp::vote::Reason::kRelayKick, kick.id, kick.until_ms - now, src);
      return true;
    }
    return false;
  };

  // The accepted register / heartbeat: nick check, then identify(), store the
  // session and ack. `proven` = the address just echoed a ping for it, and
  // that client is waiting for an ack.
  auto accept_register = [&](const sockaddr_in& src, const SessionInfo& s, bool is_register,
                             bool proven) {
    if (!version_allowed(src, s, NowMs())) return;
    if (!player_bans.empty() || !player_kicks.empty()) {
      if (shut_out(who_of(src, s, s.session_id, NowMs()), src, NowMs())) {
        const auto known = peers.find(s.session_id);
        if (known != peers.end() && KeyOf(known->second.addr) == KeyOf(src))
          remove_peer(known->first, "sent away by admin");
        return;
      }
    }
    bool enforce;
    int grace_sec;
    {
      std::lock_guard<std::mutex> lk(g_ident_mtx);
      enforce = g_ident.id_enforce;
      grace_sec = g_ident.id_grace_sec;
    }
    if (enforce) {
      namespace ident = larecomp::identity;
      const std::string nick = ident::NickFromField(s.gamertag, sizeof(s.gamertag));
      const std::pair<uint32_t, std::string> who{src.sin_addr.s_addr, ident::NormalizeNick(nick)};
      const int64_t now_ms = NowMs();
      auto ad = admitted.find(who);
      bool in = ad != admitted.end() && ad->second >= now_ms;
      if (!in && grace_sec > 0) {
        const uint64_t sid = s.session_id ? s.session_id : (0x8000000000000000ull | KeyOf(src));
        auto g = grace_start.find(sid);
        if (g == grace_start.end()) {
          auto& rate = grace_rate[src.sin_addr.s_addr];
          const int64_t minute = ident::NowUnix() / 60;  // wall clock: "per minute" as anyone reads it
          if (rate.first != minute) rate = {minute, 0};
          if (grace_rate.size() > 65536) grace_rate.clear();
          if (++rate.second <= kGraceSessionsPerIpPerMin && grace_start.size() < 65536)
            g = grace_start.emplace(sid, now_ms).first;
        }
        in = g != grace_start.end() && now_ms - g->second < int64_t(grace_sec) * 1000;
      }
      if (!in) {
        // No ack: the game never learns a vip and shows no server.
        // A peer already in (its proof lapsed) is dropped -- only when this
        // comes from its own address, since session ids are public.
        if (s.session_id) {
          auto known = peers.find(s.session_id);
          if (known != peers.end() && KeyOf(known->second.addr) == KeyOf(src))
            remove_peer(known->first, "nick no longer verified");
        }
        if (NowMs() - last_refusal_log > 2000) {
          last_refusal_log = NowMs();
          LogInfo("REFUSED gt=\"%s\" from %s: nick not verified on this relay\n",
                  Safe(s.gamertag).c_str(), AddrStr(src).c_str());
        }
        return;
      }
    }
    const int64_t now = NowMs();
    const uint32_t claimed = s.virtual_ip;
    Peer* pp = identify(src, s, is_register, now);
    if (!pp) return;
    Peer& p = *pp;
    store_session(p, s, src, now);
    if (votes.HasKicks()) votes.Seen(who_of(src, s, p.sid, now));
    if (is_register) {
      LogInfo("REGISTER vip=%s gt=\"%s\" \"%s\" port=%u host=%u %u/%u\n",
              VipStr(p.virtual_ip).c_str(), Safe(p.info.gamertag).c_str(),
              Safe(p.info.name).c_str(), p.info.host_port, p.info.is_host,
              p.info.cur_players, p.info.max_players);
    }
    // A register always gets an ack: that is how a client learns its
    // vip. A heartbeat gets one only when the client does not carry
    // the vip we hold for it (its first acks were lost), so it can
    // still learn it.
    if (proven || is_register || claimed != p.virtual_ip) send_ack(p, src);
  };

  // An unknown address: remember its register and ping it; the pong makes it
  // a peer (accept_register). Nothing is allocated or saved before that.
  auto pend = [&](const sockaddr_in& src, const SessionInfo& s, bool is_register, int64_t now) {
    const uint64_t akey = KeyOf(src);
    auto it = pending.find(akey);
    bool fresh = false;
    if (it == pending.end()) {
      // Room for it: at a cap the oldest unproven address gives way (first of
      // this IP, then of all), never the newcomer -- refusing newcomers would
      // let a trickle of forged registers lock everyone out.
      const uint32_t ip = src.sin_addr.s_addr;
      bool evicted = false;
      {
        auto q = pending_by_ip.find(ip);
        if (q != pending_by_ip.end()) {
          trim_order(q->second.order);
          if (q->second.live >= kMaxPendingPerIp && !q->second.order.empty()) {
            const uint64_t oldest = q->second.order.front().first;
            q->second.order.pop_front();
            erase_pending(pending.find(oldest));  // may drop this IP's entry: q is not used again
            evicted = true;
          }
        }
      }
      trim_order(pending_order);
      if (pending.size() >= kMaxPending && !pending_order.empty()) {
        const uint64_t oldest = pending_order.front().first;
        pending_order.pop_front();
        erase_pending(pending.find(oldest));
        evicted = true;
      }
      if (evicted && now - last_pending_cap_log >= 2000) {
        last_pending_cap_log = now;
        LogInfo("unproven addresses at the cap (%zu): the oldest gives way to %s\n", pending.size(),
                AddrStr(src).c_str());
      }
      Pending pe;
      pe.token = fresh_token();
      pe.seq = ++pending_seq;
      pe.first_ms = now;
      it = pending.emplace(akey, pe).first;
      IpPending& mine = pending_by_ip[ip];
      ++mine.live;
      mine.order.emplace_back(akey, pe.seq);
      pending_order.emplace_back(akey, pe.seq);
      fresh = true;
    }
    Pending& pe = it->second;
    pe.info = s;
    pe.is_register = pe.is_register || is_register;
    if (fresh || now - pe.last_ping_ms >= kPendingPingMs) {
      pe.last_ping_ms = now;
      send_ping(pe.token, src);
    }
  };

  // Rooms = connected components of the live game-data links; a room is named
  // by its lowest vip. Stale links (and links to peers that are gone) drop out
  // here, which is what splits a room when players stop talking.
  auto recompute_rooms = [&](int64_t now) {
    std::unordered_map<uint32_t, uint32_t> parent;
    parent.reserve(peers.size() * 2 + 1);
    for (const auto& kv : peers) parent[kv.second.virtual_ip] = kv.second.virtual_ip;
    auto find_root = [](std::unordered_map<uint32_t, uint32_t>& tree, uint32_t x) {
      uint32_t r = x;
      while (tree[r] != r) r = tree[r];
      while (tree[x] != r) {
        uint32_t next = tree[x];
        tree[x] = r;
        x = next;
      }
      return r;
    };
    auto root = [&](uint32_t x) { return find_root(parent, x); };
    // The same again over the links both sides have kept up for TogetherMs().
    std::unordered_map<uint32_t, uint32_t> together = parent;
    auto settled = parent;
    vote_refresh_due = INT64_MAX;
    auto last_sent = [&](uint32_t from, uint32_t to) {
      const auto at = dir_seen.find((static_cast<uint64_t>(from) << 32) | to);
      return at == dir_seen.end() ? int64_t{0} : at->second;
    };
    for (auto it = links.begin(); it != links.end();) {
      const uint32_t a = static_cast<uint32_t>(it->first >> 32);
      const uint32_t b = static_cast<uint32_t>(it->first & 0xFFFFFFFFu);
      const auto both = (std::min)(last_sent(a, b), last_sent(b, a));
      if (!both || now - both > LinkTtlMs() || !parent.count(a) || !parent.count(b)) {
        it = links.erase(it);
        continue;
      }
      // Hang the larger root under the smaller, so every root is its component's minimum.
      auto join = [&](std::unordered_map<uint32_t, uint32_t>& tree) {
        const uint32_t ra = find_root(tree, a), rb = find_root(tree, b);
        if (ra != rb) tree[(std::max)(ra, rb)] = (std::min)(ra, rb);
      };
      join(parent);
      if (votes_enabled && both - it->second.first_ms >= SettledMs() &&
          peers.at(vip_to_sid.at(a)).registered_version >= 3 &&
          peers.at(vip_to_sid.at(b)).registered_version >= 3) {
        join(settled);
        vote_refresh_due = (std::min)(vote_refresh_due, both + LinkTtlMs());
      }
      if (both - it->second.first_ms >= TogetherMs()) join(together);
      ++it;
    }
    vote_members.clear();
    for (auto& kv : peers) {
      Peer& p = kv.second;
      p.vote_room = find_root(settled, p.virtual_ip);
      if (votes_enabled && p.registered_version >= 3) vote_members[p.vote_room].push_back(p.sid);
      kv.second.room = root(kv.second.virtual_ip);
      kv.second.together = find_root(together, kv.second.virtual_ip);
    }
    room_members.clear();
    for (auto& kv : peers) room_members[kv.second.room].push_back(&kv.second);
    host_peers.clear();
    for (auto& kv : peers) {
      Peer& p = kv.second;
      if (p.info.is_host) p.host_grace_until_ms = 0;
      if (p.info.is_host || p.host_grace_until_ms > now)
        host_peers.insert(p.virtual_ip);
      else
        p.host_grace_until_ms = 0;
    }
    for (auto it = lan_reach.begin(); it != lan_reach.end();) {
      auto& neighbors = it->second;
      for (auto n = neighbors.begin(); n != neighbors.end();) {
        if (now >= n->second)
          n = neighbors.erase(n);
        else
          ++n;
      }
      if (neighbors.empty())
        it = lan_reach.erase(it);
      else
        ++it;
    }
    for (auto it = bcast_reach.begin(); it != bcast_reach.end();) {
      auto& receivers = it->second;
      for (auto r = receivers.begin(); r != receivers.end();) {
        if (now >= r->second)
          r = receivers.erase(r);
        else
          ++r;
      }
      if (receivers.empty())
        it = bcast_reach.erase(it);
      else
        ++it;
    }
    for (auto it = dir_seen.begin(); it != dir_seen.end();) {
      const uint32_t a = static_cast<uint32_t>(it->first >> 32);
      const uint32_t b = static_cast<uint32_t>(it->first & 0xFFFFFFFFu);
      if (now - it->second > LinkTtlMs() || !parent.count(a) || !parent.count(b))
        it = dir_seen.erase(it);
      else
        ++it;
    }
#ifdef LARECOMP_RELAY_TESTING
    g_test_reach_entries.store(static_cast<int64_t>(lan_reach.size() + bcast_reach.size()),
                               std::memory_order_relaxed);
    g_test_recompute_count.fetch_add(1, std::memory_order_relaxed);
    g_test_last_recompute_ms.store(now, std::memory_order_relaxed);
#endif
#ifdef LARECOMP_RELAY_INDEX_CHECKS
    check_indices();
#endif
  };

  // A new game-data link joins two rooms at once (the periodic recompute only
  // has to handle splits), so a broadcast sent right after the first unicast
  // already reaches the new member.
  auto merge_rooms = [&](uint32_t a, uint32_t b) {
    if (a == b) return;
    const uint32_t keep = a < b ? a : b;
    const uint32_t gone = a < b ? b : a;
    auto& keep_members = room_members[keep];
    auto gone_it = room_members.find(gone);
    if (gone_it != room_members.end()) {
      keep_members.insert(keep_members.end(), gone_it->second.begin(), gone_it->second.end());
      room_members.erase(gone_it);
    }
    for (auto& kv : peers)
      if (kv.second.room == gone) kv.second.room = keep;
#ifdef LARECOMP_RELAY_INDEX_CHECKS
    check_indices();
#endif
  };

  // How many peers each room holds, read from room_members (kept current by
  // every join, leave and merge) instead of counting all peers per query.
  auto room_sizes = [&]() { return RoomSizes{&room_members}; };
  // Whether two players of one room have been in it long enough to be counted
  // and to hear each other (kTogetherMs). One is always together with oneself.
  auto are_together = [&](const Peer& a, const Peer& b) {
    return &a == &b || (a.room == b.room && (TogetherMs() <= 0 || a.together == b.together));
  };
  // The players a room list gives for `host`'s room.
  auto players_with = [&](const Peer& host) {
    const auto at = room_members.find(host.room);
    if (at == room_members.end()) return 1;
    int count = 0;
    for (const Peer* member : at->second) count += are_together(host, *member) ? 1 : 0;
    return (std::max)(count, 1);
  };
  uint32_t list_seed = 0;  // players new to the host list start at different rooms

  // A game packet can join two whole rooms. Check before forwarding it,
  // including the first packet of a join and any temporary broadcast reach.
  auto can_link = [&](const Peer& a, const Peer& b) {
    if (votes.HasKicks() && votes.Between(a.sid, b.sid)) return false;
    if (!small_rooms() || a.room == b.room) return true;
    return room_sizes().find(a.room)->second + room_sizes().find(b.room)->second <= 16;
  };

  // Lobby chat. A player's text is forwarded and dropped: never logged, never stored.
  auto chat_header = [&](void* out, uint8_t type) {
    auto* h = static_cast<MsgHeader*>(out);
    h->magic = kMagic;
    h->version = kProtocolVersion;
    h->type = type;
  };

  auto chat_tick = [&](Peer& p, int64_t now) {
    if (now < p.chat_hold_ms) return;
    p.chat_out.Tick(now, [&](uint32_t id, const ChatLine& line) {
      uint8_t out[sizeof(MsgHeader) + sizeof(larecomp::chat::DeliverBody) + larecomp::chat::kTextMax];
      chat_header(out, larecomp::chat::kChatDeliver);
      larecomp::chat::DeliverBody body{};
      body.id = id;
      std::memcpy(body.name, line.name, sizeof(body.name));
      body.len = static_cast<uint16_t>(line.text.size());
      std::memcpy(out + sizeof(MsgHeader), &body, sizeof(body));
      std::memcpy(out + sizeof(MsgHeader) + sizeof(body), line.text.data(), line.text.size());
      send_to(out, static_cast<int>(sizeof(MsgHeader) + sizeof(body) + line.text.size()), p.addr);
    });
  };

  // False when that player's queue is full: it misses the line.
  auto chat_queue = [&](Peer& p, const ChatLine& line, int64_t now) {
    if (!p.chat_seeded) {
      p.chat_out.Seed(static_cast<uint32_t>(now));
      p.chat_seeded = true;
    }
    return p.chat_out.Push(line);
  };

  auto linked_since = [&](const Peer& a, const Peer& b, int64_t now) -> int64_t {
    auto edge = links.find(LinkKey(a.virtual_ip, b.virtual_ip));
    if (edge == links.end()) return 0;
    for (uint64_t key : {(uint64_t(a.virtual_ip) << 32) | b.virtual_ip, (uint64_t(b.virtual_ip) << 32) | a.virtual_ip}) {
      auto it = dir_seen.find(key);
      if (it == dir_seen.end() || now - it->second > LinkTtlMs()) return 0;
    }
    return edge->second.first_ms;
  };
  auto deliver_early = [&](int64_t now) {
    for (auto& [sid, receiver] : peers) {
      if (receiver.early.empty()) continue;
      std::erase_if(receiver.early, [&](const Peer::EarlyLine& pending) {
        auto it = peers.find(pending.sender);
        if (it == peers.end() || linked_since(it->second, receiver, now) != pending.linked_at) return true;
        if (!are_together(it->second, receiver)) return false;
        return chat_queue(receiver, pending.line, now);
      });
      chat_tick(receiver, now);
    }
  };

  // Votes to kick (vote_kick.h).
  auto vote_players = [&](const Peer* one, int64_t now) {
    std::vector<larecomp::vote::Player> out;
    for (const auto& [room, members] : vote_members) {
      if (one && one->vote_room != room) continue;
      for (uint64_t sid : members) {
        const auto& p = peers.at(sid);
        out.push_back({who_of(p.addr, p.info, sid, now), p.virtual_ip, room,
                       Safe(p.info.gamertag).c_str(), p.CanVote(now)});
      }
    }
    return out;
  };

  // A game without votes knows nothing of the notices, but it has the chat.
  auto say_to = [&](uint64_t sid, const std::string& text, int64_t now) {
    const auto it = peers.find(sid);
    if (it == peers.end() || it->second.CanVote(now)) return;
    ChatLine line;
    std::memcpy(line.name, larecomp::chat::kServerName.data(), larecomp::chat::kServerName.size());
    line.text = text;
    if (chat_queue(it->second, line, now)) chat_tick(it->second, now);
  };
  auto minutes_text = [](int64_t left_ms) {
    const int64_t minutes = std::max<int64_t>(1, (left_ms + 59'999) / 60'000);
    return std::to_string(minutes) + (minutes == 1 ? " minute" : " minutes");
  };

  auto push_vote = [&](larecomp::vote::Vote& v, const std::unordered_map<uint64_t, uint32_t>& room_of, int64_t now) {
    if (now < v.next_push_ms) return;
    v.next_push_ms = now + (v.phase == larecomp::vote::Phase::kOpen ? 1000 : 400);
    larecomp::vote::VoteTell body;
    body.vote = v.id;
    body.phase = static_cast<uint8_t>(v.phase);
    body.yes = static_cast<uint8_t>(v.Count(1));
    body.no = static_cast<uint8_t>(v.Count(-1));
    body.needed = static_cast<uint8_t>(v.Needed());
    body.eligible = static_cast<uint8_t>(v.voters.size());
    body.left_ms = static_cast<uint16_t>(std::clamp<int64_t>(v.ends_ms - now, 0, 65535));
    larecomp::vote::SetName(body.target, v.target.name);
    larecomp::vote::SetName(body.caller, v.caller.name);
    for (const auto& [sid, p] : peers) {
      const auto at = room_of.find(sid);
      if (!p.CanVote(now) || at == room_of.end() || at->second != v.room) continue;
      body.role = static_cast<uint8_t>(v.RoleOf(sid));
      tell(body, p.addr);
    }
  };

  // Drops whatever ties two players that a kick now keeps apart.
  auto cut_links = [&] {
    auto apart = [&](uint32_t a, uint32_t b) {
      const auto sa = vip_to_sid.find(a), sb = vip_to_sid.find(b);
      return sa != vip_to_sid.end() && sb != vip_to_sid.end() && votes.Between(sa->second, sb->second);
    };
    auto apart_key = [&](const auto& kv) {
      return apart(static_cast<uint32_t>(kv.first >> 32), static_cast<uint32_t>(kv.first & 0xFFFFFFFFu));
    };
    std::erase_if(links, apart_key);
    std::erase_if(dir_seen, apart_key);
    for (auto* reach : {&lan_reach, &bcast_reach})
      for (auto& [from, to] : *reach) {
        const uint32_t vip = from;
        std::erase_if(to, [&](const auto& kv) { return apart(vip, kv.first); });
      }
  };

  auto vote_tick = [&](int64_t now) {
    namespace vk = larecomp::vote;
    if (votes.Idle()) return;
    const auto players = vote_players(nullptr, now);
    std::unordered_map<uint64_t, uint32_t> room_of;
    for (const vk::Player& p : players) room_of[p.who.sid] = p.room;
    const auto events = votes.Tick(players, now);
    for (vk::Vote& v : votes.votes()) {
      if (std::find(events.decided.begin(), events.decided.end(), v.id) != events.decided.end()) {
        LogInfo("VOTE %u room=%s kick gt=\"%s\" called by gt=\"%s\": %s, %d yes %d no of %zu\n", v.id,
                VipStr(v.room).c_str(), v.target.name.c_str(), v.caller.name.c_str(),
                v.phase == vk::Phase::kPassed ? "PASSED" : "failed", v.Count(1), v.Count(-1), v.voters.size());
        for (const vk::RoomKick& k : votes.kicks())
          if (k.id == v.id)
            say_to(v.target.who.sid, "The room voted to kick you. You can come back in " + minutes_text(k.until_ms - now) + ".", now);
      }
      push_vote(v, room_of, now);
    }
    for (const vk::RoomKick& k : votes.kicks()) {
      // Leave now: said for as long as the kicked game is still in that room.
      if (now >= k.from_ms + 3000) continue;
      auto& next = voted_out_next[k.id];
      if (now < next) continue;
      next = now + 1000;
      for (const uint64_t sid : k.targets) {
        const auto it = peers.find(sid);
        if (it != peers.end() && k.room && (room_of[sid] == k.room || k.active))
          notice(k.active ? vk::Reason::kKeptOut : vk::Reason::kVotedOut, k.id, k.until_ms - now, it->second.addr);
      }
    }
    std::erase_if(voted_out_next, [&](const auto& n) { return now > n.second + 10000; });
    if (!events.active.empty()) {
      cut_links();
      recompute_rooms(now);
    }
  };

  auto vote_message = [&](const uint8_t* body, size_t len, const sockaddr_in& src) {
    namespace vk = larecomp::vote;
    Peer* sp = peer_by_addr(src);  // only an address that echoed a ping
    if (!votes_enabled || !sp || sp->registered_version < 3 || SessionOnlineVersion(sp->info) < 3 ||
        !vk::ValidRequest(body, len)) return;
    const int64_t now = NowMs();
    const bool here = body[0] == uint8_t(vk::Ask::kHere);
    if (!here && (!sp->CanVote(now) || now > vote_refresh_due || !sp->vote_room)) return;
    if (!sp->vote_budget.Take(10, now)) return;
    if (here) sp->votes_until = now + 3 * vk::kHereEveryMs;
    switch (static_cast<vk::Ask>(body[0])) {
      case vk::Ask::kRoster: {
        if (!sp->roster_budget.Take(4, now)) return;
        vk::RosterAsk ask;
        if (!vk::Read(body, len, ask)) return;
        uint8_t out[sizeof(MsgHeader) + vk::kRosterBytesMax] = {};
        MsgHeader h{};
        h.magic = kMagic;
        h.version = kProtocolVersion;
        h.type = vk::kFromRelay;
        vk::RosterHead head;
        size_t at = sizeof(h) + sizeof(head);
        const auto group = vote_members.find(sp->vote_room);
        if (group == vote_members.end()) return;
        for (uint64_t sid : group->second) {
          const Peer& p = peers.at(sid);
          if (head.count >= vk::kRosterMax) break;
          vk::RosterEntry e{};
          e.vip = p.virtual_ip;
          vk::SetName(e.name, Safe(p.info.gamertag).c_str());
          e.flags = (p.info.is_host ? vk::kRosterHost : 0) | (sid == sp->sid ? vk::kRosterYou : 0);
          std::memcpy(out + at, &e, sizeof(e));
          at += sizeof(e);
          ++head.count;
        }
        std::memcpy(out, &h, sizeof(h));
        std::memcpy(out + sizeof(h), &head, sizeof(head));
        send_to(out, static_cast<int>(at), src);
        return;
      }
      case vk::Ask::kStart: {
        if (!sp->start_budget.Take(2, now)) return;
        vk::StartAsk ask;
        if (!vk::Read(body, len, ask)) return;
        const size_t before = votes.votes().size();
        const auto room = vote_players(sp, now);
        const auto started = votes.Start(who_of(sp->addr, sp->info, sp->sid, now), ask.target_vip, room, now);
        vk::AnswerTell answer;
        answer.nonce = ask.nonce;
        answer.answer = static_cast<uint8_t>(started.answer);
        answer.wait_sec = static_cast<uint16_t>(std::min<int64_t>((started.wait_ms + 999) / 1000, 65535));
        tell(answer, src);
        if (votes.votes().size() > before) {
          const vk::Vote& v = votes.votes().back();
          LogInfo("VOTE %u room=%s kick gt=\"%s\" called by gt=\"%s\"\n", v.id, VipStr(v.room).c_str(),
                  v.target.name.c_str(), v.caller.name.c_str());
          say_to(v.target.who.sid, v.caller.name + " called a vote to kick you from this room.", now);
        }
        return;
      }
      case vk::Ask::kCast: {
        vk::CastAsk ask;
        if (!vk::Read(body, len, ask)) return;
        votes.Cast(sp->sid, ask.vote, ask.yes != 0, now);
        return;
      }
      case vk::Ask::kHere:
        return;
    }
  };

  // The cars players sell each other (car_market.h). Same rules as the votes: the same version, a proven address,
  // and only for who has been in the room a while.
  auto market_message = [&](const uint8_t* body, size_t len, const sockaddr_in& src) {
    namespace mk = larecomp::market;
    Peer* sp = peer_by_addr(src);
    if (!votes_enabled || !sp || sp->registered_version < 3 || SessionOnlineVersion(sp->info) < 3 ||
        !mk::ValidRequest(body, len)) return;
    const int64_t now = NowMs();
    if (!sp->market_budget.Take(10, now)) return;
    const bool rooms_known = now <= vote_refresh_due;
    const auto me = who_of(sp->addr, sp->info, sp->sid, now);
    switch (static_cast<mk::Ask>(body[0])) {
      case mk::Ask::kOffer:
        market.Offer(sp->sid, body, now);
        return;
      case mk::Ask::kList: {
        if (!rooms_known || !sp->vote_room) return;
        const auto list = market.List(sp->sid, vote_players(sp, now), now);
        uint8_t out[sizeof(MsgHeader) + mk::kListBytesMax];
        MsgHeader h{};
        h.magic = kMagic;
        h.version = kProtocolVersion;
        h.type = larecomp::vote::kFromRelay;
        mk::ListHead head;
        head.count = static_cast<uint8_t>(list.size());
        std::memcpy(out, &h, sizeof(h));
        std::memcpy(out + sizeof(h), &head, sizeof(head));
        if (!list.empty()) std::memcpy(out + sizeof(h) + sizeof(head), list.data(), list.size() * sizeof(list[0]));
        send_to(out, static_cast<int>(sizeof(h) + sizeof(head) + list.size() * sizeof(list[0])), src);
        return;
      }
      case mk::Ask::kBuy: {
        // Who is with whom is being worked out again: no answer yet, the game asks again in a moment.
        if (!rooms_known) return;
        mk::BuyAsk ask;
        std::memcpy(&ask, body, sizeof(ask));
        const auto room = sp->vote_room ? vote_players(sp, now) : std::vector<larecomp::vote::Player>{};
        const auto result = market.Buy(sp->sid, ask, room, now);
        mk::AnswerTell answer;
        answer.nonce = ask.nonce;
        answer.answer = static_cast<uint8_t>(result.answer);
        answer.sale = result.sale;
        answer.wait_sec = static_cast<uint16_t>(std::min<int64_t>((result.wait_ms + 999) / 1000, 65535));
        tell(answer, src);
        return;
      }
      case mk::Ask::kDone: {
        mk::DoneAsk ask;
        std::memcpy(&ask, body, sizeof(ask));
        const mk::Sale* sold = nullptr;
        if (!market.Done(me, ask, &sold)) return;
        if (sold)
          LogInfo("SALE %u gt=\"%s\" bought the car of gt=\"%s\"\n", sold->id, sold->buyer_name.c_str(),
                  sold->seller_name.c_str());
        mk::DoneAckTell ack;
        ack.sale = ask.sale;
        tell(ack, src);
        return;
      }
      case mk::Ask::kPaid: {
        mk::PaidAsk ask;
        std::memcpy(&ask, body, sizeof(ask));
        market.Paid(me, ask.sale);
        return;
      }
    }
  };

  auto market_tick = [&](int64_t now) {
    namespace mk = larecomp::market;
    if (market.Idle()) return;
    for (const mk::Sale* s : market.Tick(now)) {
      mk::SoldTell body;
      body.sale = s->id;
      larecomp::vote::SetName(body.buyer, s->buyer_name);
      // The seller may have come back since, as another session.
      const Peer* to = nullptr;
      if (const auto it = peers.find(s->seller.sid); it != peers.end()) to = &it->second;
      for (auto it = peers.begin(); !to && it != peers.end(); ++it)
        if (larecomp::vote::SamePerson(who_of(it->second.addr, it->second.info, it->first, now), s->seller)) to = &it->second;
      if (to) tell(body, to->addr);
    }
  };

  // A player a room keeps out tried to reach it.
  auto tell_kept_out = [&](uint64_t a, uint64_t b, int64_t now) {
    uint64_t sid = 0;
    const auto* kick = votes.Between(a, b, &sid);
    const auto it = peers.find(sid);
    if (!kick || it == peers.end() || now - it->second.kept_out_told_ms < 5000) return;
    it->second.kept_out_told_ms = now;
    notice(larecomp::vote::Reason::kKeptOut, kick->id, kick->until_ms - now, it->second.addr);
  };

  // Friends (friends_service.h). Who a peer is comes from the nick check: the
  // key that proved its address and gamertag. Without it there are no friends.
  auto nick_of = [](const Peer& p) {
    return larecomp::identity::NickFromField(p.info.gamertag, sizeof(p.info.gamertag));
  };
  auto proof_of = [&](const Peer& p, int64_t now) -> const Proof* {
    const std::pair<uint32_t, std::string> who{p.addr.sin_addr.s_addr, larecomp::identity::NormalizeNick(nick_of(p))};
    const auto ad = admitted.find(who);
    const auto key = proven.find(who);
    if (ad == admitted.end() || ad->second < now || key == proven.end()) return nullptr;
    return &key->second;
  };
  auto friend_id = [&](const Peer& p, int64_t now, larecomp::friends::Id& id) {
    const Proof* proof = proof_of(p, now);
    if (proof) id = proof->id;
    return proof != nullptr;
  };
  // What the friends service is told of a player with a proven key, in the room `host` hosts.
  auto member_of = [&](const Peer& p, const larecomp::friends::Id& id, const Peer* host) {
    larecomp::friends::Member m;
    m.id = id;
    m.nick = nick_of(p);
    m.room = p.room;
    if (host) {
      const SessionInfo& s = host->info;
      m.host_vip = host->virtual_ip;
      const auto limit = room_limit(s.max_players);
      m.room_full = limit && s.cur_players >= limit;
      for (uint16_t i = 0; i < s.prop_count && i < kMaxSessionProps; ++i)
        if (!larecomp::online_version::IsReservedProp(s.props[i].id)) m.props.push_back({s.props[i].id, s.props[i].value});
    }
    return m;
  };
  // Who plays without a proven key is a name, for the recent players of its room.
  auto guest_id = [](const std::string& nick) {
    larecomp::friends::Id id{};
    const std::string stand_in = "guest" + nick;
    crypto_blake2b(id.data(), id.size(), reinterpret_cast<const uint8_t*>(stand_in.data()), stand_in.size());
    return id;
  };
  auto guest_of = [&](const Peer& p) {
    larecomp::friends::Member m;
    m.nick = nick_of(p);
    m.id = guest_id(m.nick);
    m.room = p.room;
    m.guest = true;
    return m;
  };

  // Friends shared with another relay (relay_link.h). The hub keeps the service for both; the spoke passes
  // its players' messages on while the hub answers and serves them itself while it does not.
  namespace link = larecomp::relay_link;
  std::optional<link::End> link_end;
  link::Key link_key{};
  socket_t link_sock = INVALID_SOCKET;  // the spoke's own; the hub uses the relay's
  sockaddr_in link_hub{};               // the spoke's hub
  sockaddr_in link_peer{};              // the hub's spoke, as last heard
  uint64_t link_peer_boot = 0;          // the run of the other relay that last answered this one
  uint32_t link_from = 0;
  int64_t link_heard = 0, link_sent = 0, link_opened = 0, link_quiet_since = 0, link_complained = 0;
  bool link_up = false;
  // The hub: the spoke's players, and when each was last told.
  struct LinkMember {
    larecomp::friends::Member member;
    larecomp::identity::Ticket ticket{};  // as last checked
    int64_t heard = 0;
    Bucket messages, reports;  // what the player says, and what the spoke says about the player
  };
  std::map<larecomp::friends::Id, LinkMember> link_members;
  std::map<std::pair<larecomp::friends::Id, uint32_t>, std::pair<larecomp::friends::Member, int64_t>> link_guests;
  Bucket link_budget, link_guest_budget;
  // The hub: when each player of its own last sent a friends message. Of one who is on both relays, the one
  // heard last counts.
  std::map<larecomp::friends::Id, int64_t> here_heard;
  // The spoke: where each player passed on is reached, when it last wrote, and how much it may still pass on.
  struct LinkPlayer {
    sockaddr_in addr{};
    int64_t heard = 0;
    Bucket messages;
  };
  std::map<larecomp::friends::Id, LinkPlayer> link_players;
  std::map<uint32_t, int64_t> link_rooms_told;  // the spoke: when each room's guest names went
  auto link_close = [&] {
    if (link_sock != INVALID_SOCKET) LARECOMP_CLOSESOCK(link_sock);
    link_sock = INVALID_SOCKET;
  };
  auto link_wall_us = [] {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count());
  };
  // Why the link is not up, for the log, at most once in ten minutes.
  auto link_complain = [&](const char* why) {
    const int64_t now = NowMs();
    if (link_complained && now - link_complained < 600000) return;
    link_complained = now;
    LogInfo("link: %s\n", why);
  };
  // Takes up the configured link, again after a change.
  bool link_keyless_told = false;
  auto link_read = [&] {
    Identity id;
    {
      std::lock_guard<std::mutex> lk(g_ident_mtx);
      id = g_ident;
    }
    const link::Role role = id.link_hub_ip ? link::Role::kSpoke : link::Role::kHub;
    link_from = id.link_from_ip;
    // Without the nick server's key no player can be checked, on either relay.
    const bool on = id.link_on && id.id_enforce;
    if (id.link_on && !id.id_enforce && !link_keyless_told)
      LogInfo("link: off; both relays need identity_master_key, the nick check, for a link\n");
    link_keyless_told = id.link_on && !id.id_enforce;
    const bool same = link_end && on && link_end->role() == role && link_key == id.link_key &&
                      link_hub.sin_addr.s_addr == id.link_hub_ip && link_hub.sin_port == htons(id.link_hub_port);
    if (same) return;
    link_close();
    link_end.reset();
    link_members.clear();
    link_guests.clear();
    link_players.clear();
    link_rooms_told.clear();
    here_heard.clear();
    link_peer_boot = 0;
    link_quiet_since = NowMs();
    link_complained = 0;
    link_heard = link_sent = 0;
    link_up = false;
    link_peer = {};
    link_hub = {};
    link_key = id.link_key;
    if (!on) {
      g_status_link.store(0);
      return;
    }
    link_hub.sin_family = AF_INET;
    link_hub.sin_addr.s_addr = id.link_hub_ip;
    link_hub.sin_port = htons(id.link_hub_port);
    link_end.emplace(id.link_key, role);
    g_status_link.store(role == link::Role::kHub ? 1 : 3);
    LogInfo("link: this relay is the %s; friends are its own until the other answers\n",
            role == link::Role::kHub ? "hub" : "spoke");
  };
  auto link_send_to = [&](link::Kind kind, const void* data, size_t len, const sockaddr_in& dst, uint64_t echo) {
    if (!link_end) return;
    const std::vector<uint8_t> out =
        link_end->Seal(kMagic, kProtocolVersion, kind, data, len, link_wall_us(), echo);
    if (link_end->role() == link::Role::kHub) {
      if (dst.sin_port) send_to(out.data(), static_cast<int>(out.size()), dst);
    } else if (link_sock != INVALID_SOCKET) {
      send(link_sock, reinterpret_cast<const char*>(out.data()), static_cast<int>(out.size()),
           larecomp::online::SendFlags());
    }
  };
  auto link_send = [&](link::Kind kind, const void* data, size_t len) {
    link_send_to(kind, data, len, link_peer, link_peer_boot);
  };
  auto link_master_key = [&] {
    std::array<uint8_t, 32> key{};
    std::lock_guard<std::mutex> lk(g_ident_mtx);
    std::memcpy(key.data(), g_ident.id_master_key, key.size());
    return key;
  };
  // The keepalive. The spoke's names the nick server's key it checks players with, and the hub answers only
  // one that checks them with the same.
  auto link_alive = [&] {
    if (link_end->role() == link::Role::kHub) {
      link_send(link::Kind::kAlive, nullptr, 0);
      return;
    }
    const auto key = link_master_key();
    link_send(link::Kind::kAlive, key.data(), key.size());
  };
  link_read();

  auto friends_online = [&](int64_t now) {
    std::unordered_map<uint32_t, const Peer*> hosts;  // room -> its host
    for (const auto& kv : peers)
      if (kv.second.info.is_host) hosts.emplace(kv.second.room, &kv.second);
    std::vector<larecomp::friends::Member> online;
    for (const auto& kv : peers) {
      const Peer& p = kv.second;
      larecomp::friends::Id id{};
      if (!friend_id(p, now, id)) continue;
      const auto h = hosts.find(p.room);
      online.push_back(member_of(p, id, h == hosts.end() ? nullptr : h->second));
    }
    for (const auto& kv : peers) {
      const Peer& p = kv.second;
      if (proof_of(p, now) || nick_of(p).empty()) continue;
      online.push_back(guest_of(p));
    }
    // The linked relay's players. One who is also here counts where it was heard last.
    if (!link_members.empty()) {
      std::set<larecomp::friends::Id> here, moved;
      for (const auto& m : online)
        if (!m.guest) here.insert(m.id);
      std::vector<const larecomp::friends::Member*> there;
      for (const auto& [id, told] : link_members) {
        if (now - told.heard > larecomp::friends::kStateStaleMs) continue;
        if (here.count(id)) {
          const auto last = here_heard.find(id);
          if (last != here_heard.end() && last->second >= told.heard) continue;
          moved.insert(id);
        }
        there.push_back(&told.member);
      }
      if (!moved.empty())
        online.erase(std::remove_if(online.begin(), online.end(),
                                    [&](const auto& m) { return !m.guest && moved.count(m.id); }),
                     online.end());
      for (const auto* m : there) online.push_back(*m);
    }
    for (const auto& [key, guest] : link_guests)
      if (now - guest.second <= larecomp::friends::kStateStaleMs) online.push_back(guest.first);
    return online;
  };

  // One friends message of a proven player, of this relay or of the spoke. `reply(type, data, size)` sends
  // that player what comes back.
  auto friends_serve = [&](const larecomp::friends::Id& id, uint8_t type, const uint8_t* body, size_t len,
                           int64_t now, const auto& reply) {
    namespace nf = larecomp::friends;
    // Signed by the same key that proved the gamertag, or nothing.
    if (!nf::CheckBody(type, body, len, id.data())) return;
    len -= nf::kSigSize;
    if (type == nf::kSync) {
      if (!friends.Sync(id, body, len, now)) return;
      for (const auto& part : friends.State(id, friends_online(now), now)) reply(nf::kState, part.data(), part.size());
      return;
    }
    if (type == nf::kProfile) {
      if (len == sizeof(nf::PictureSet))
        friends.SetPicture(id, body, len);
      else
        friends.SetProfile(id, body, len);
      return;
    }
    if (type == nf::kProfileGet && len == sizeof(nf::PictureGet)) {
      for (const auto& part : friends.Picture(id, body, len, friends_online(now), now))
        reply(nf::kProfile, &part, sizeof(part));
      return;
    }
    if (type == nf::kProfileGet) {
      nf::ProfileData card{};
      if (friends.Profile(id, body, len, friends_online(now), now, card)) reply(nf::kProfile, &card, sizeof(card));
      return;
    }
    nf::ReplyBody answer{};
    if (friends.Action(id, body, len, friends_online(now), now, answer)) reply(nf::kReply, &answer, sizeof(answer));
  };

  // A friends join answered with a room: the game then looks for that room in its host list, which holds only
  // a few, so it goes first. Once for each join, so that an answer sent again does not undo a later pick.
  auto hint_join = [&](Peer& p, uint8_t kind, const void* data, size_t size) {
    namespace nf = larecomp::friends;
    if (kind != nf::kReply || size != sizeof(nf::ReplyBody)) return;
    nf::ReplyBody answer;
    std::memcpy(&answer, data, sizeof(answer));
    if (answer.op != static_cast<uint8_t>(nf::Op::kJoin) || !answer.ok || !answer.host_vip ||
        p.hinted_join == static_cast<int64_t>(answer.seq))
      return;
    p.hinted_join = answer.seq;
    if (target_hints.size() > 4096) target_hints.clear();
    target_hints[p.addr.sin_addr.s_addr] = {answer.host_vip, NowMs() + kTargetHintMs};
  };

  auto friends_message = [&](uint8_t type, const uint8_t* body, size_t len, const sockaddr_in& src) {
    namespace nf = larecomp::friends;
    Peer* sp = peer_by_addr(src);  // only an address that echoed a ping
    if (!sp) return;
    const int64_t now = NowMs();
    if (len > nf::kBodyMax || !sp->friends_budget.Take(20, now)) return;
    auto reply = [&](uint8_t kind, const void* data, size_t size) {
      hint_join(*sp, kind, data, size);
      std::vector<uint8_t> out(sizeof(MsgHeader) + size);
      auto* h = reinterpret_cast<MsgHeader*>(out.data());
      h->magic = kMagic;
      h->version = kProtocolVersion;
      h->type = kind;
      std::memcpy(out.data() + sizeof(MsgHeader), data, size);
      send_to(out.data(), static_cast<int>(out.size()), src);
    };
    nf::Id id;
    if (!friend_id(*sp, now, id)) {
      if (type != nf::kSync) return;
      nf::StateHead head{};
      head.parts = 1;
      head.status = nf::kStateNotVerified;
      reply(nf::kState, &head, sizeof(head));
      return;
    }
    // A spoke whose hub answers only passes the message on, with who sends it. The hub checks the ticket and
    // the signature again. With a sync go the names of who else is in the room without a proven key.
    if (link_up && link_end && link_end->role() == link::Role::kSpoke) {
      // By player, however many connections carry the same name.
      LinkPlayer& from = link_players[id];
      from.addr = src;
      from.heard = now;
      if (!from.messages.Take(link::kMessagesPerPlayer, now)) return;
      const Peer* host = nullptr;
      for (const auto& kv : peers)
        if (kv.second.info.is_host && kv.second.room == sp->room) {
          host = &kv.second;
          break;
        }
      const Proof* proof = proof_of(*sp, now);
      const std::vector<uint8_t> who = link::PackMember(member_of(*sp, id, host), &proof->ticket);
      link_send(link::Kind::kMember, who.data(), who.size());
      if (type == nf::kSync && now - link_rooms_told[sp->room] >= link::kGuestsEveryMs) {
        link_rooms_told[sp->room] = now;
        int sent = 0;
        for (const auto& kv : peers) {
          const Peer& p = kv.second;
          if (p.room != sp->room || proof_of(p, now) || nick_of(p).empty()) continue;
          if (++sent > link::kGuestsPerRoom) break;
          const std::vector<uint8_t> guest = link::PackMember(guest_of(p), nullptr);
          link_send(link::Kind::kMember, guest.data(), guest.size());
        }
      }
      const std::vector<uint8_t> what = link::PackPlayer(id, type, body, len);
      link_send(link::Kind::kFromPlayer, what.data(), what.size());
      return;
    }
    if (link_end) here_heard[id] = now;
    friends_serve(id, type, body, len, now, reply);
  };

  int64_t link_ticket_told = 0;
  // One of the spoke's players, or a name for the rooms. False for one the hub will not take.
  auto link_take_member = [&](const std::vector<uint8_t>& body, int64_t now) {
    namespace ident = larecomp::identity;
    larecomp::friends::Member m;
    ident::Ticket ticket{};
    if (!link::UnpackMember(body, m, ticket)) return false;
    m.relay = 1;
    if (m.guest) {
      if (m.nick.empty() || !link_guest_budget.Take(link::kGuestPacketsPerSecond, now)) return false;
      m.id = guest_id(m.nick);
      const std::pair<larecomp::friends::Id, uint32_t> where{m.id, m.room};
      if (link_guests.size() >= link::kMaxLinkPlayers && !link_guests.count(where)) return false;
      link_guests[where] = {std::move(m), now};
      return true;
    }
    const auto at = link_members.find(m.id);
    if (at == link_members.end() && link_members.size() >= link::kMaxLinkPlayers) return false;
    // The player's own share first: what that refuses costs the others nothing.
    if (at != link_members.end() && !at->second.reports.Take(link::kMessagesPerPlayer, now)) return false;
    if (!link_budget.Take(link::kPacketsPerSecond, now)) return false;
    // Who the player is comes from the nick server: the ticket names this key and this name. A ticket may
    // run out while its player is still admitted here, hence the margin.
    auto refused = [&] {
      if (!link_ticket_told || now - link_ticket_told >= 600000) {
        link_ticket_told = now;
        LogInfo("link: refused a player of the other relay: its ticket is not one from this relay's nick server, "
                "or has run out\n");
      }
      return false;
    };
    const int64_t then = ident::NowUnix() - ident::kAdmitSec;
    if (std::memcmp(ticket.body.pubkey, m.id.data(), larecomp::friends::kIdSize) != 0 ||
        ident::NormalizeNick(ident::TicketNick(ticket)) != ident::NormalizeNick(m.nick) ||
        static_cast<int64_t>(ticket.body.expires) <= then) {
      return refused();
    }
    if (at == link_members.end() || std::memcmp(&at->second.ticket, &ticket, sizeof(ticket)) != 0) {
      Identity id;
      {
        std::lock_guard<std::mutex> lk(g_ident_mtx);
        id = g_ident;
      }
      if (!ident::CheckTicket(id.id_master_key, ticket, then)) return refused();
    }
    LinkMember& slot = link_members[m.id];
    slot.ticket = ticket;
    slot.heard = now;
    slot.member = std::move(m);
    return true;
  };

  // A packet of the other relay. Anything that does not open with the key is dropped without an answer.
  auto link_receive = [&](const uint8_t* data, size_t size, const sockaddr_in& src) {
    if (!link_end) return;
    const bool hub = link_end->role() == link::Role::kHub;
    // A draining hub goes quiet, so that the spoke finds the relay that takes over.
    if (hub && (g_drain_active.load() || (link_from && src.sin_addr.s_addr != link_from))) return;
    link::Kind kind{};
    link::From from;
    std::vector<uint8_t> body;
    if (!link_end->Open(data, size, link_wall_us(), kind, body, from)) {
      if (!link_up)
        link_complain(link::OtherVersion(data, size)
                          ? "the other relay has another version of the link; update both"
                          : "refused a packet; check that both relays have the same key and that their clocks agree");
      return;
    }
    if (hub && kind == link::Kind::kAlive) {
      const auto key = link_master_key();
      if (body.size() != key.size() || std::memcmp(body.data(), key.data(), key.size()) != 0) {
        link_complain("no link: the other relay has another identity_master_key than this one");
        return;
      }
    }
    // The first word of a new run of the other relay, or a packet meant for an earlier run of this one. A
    // keepalive is answered, so that its sender learns this run; nothing else is taken from it.
    if (!from.current) {
      if (hub && kind == link::Kind::kAlive) link_send_to(link::Kind::kAlive, nullptr, 0, src, from.boot);
      return;
    }
    const int64_t now = NowMs();
    link_heard = now;
    if (!link_up) {
      link_up = true;
      g_status_link.store(hub ? 2 : 4);
      LogInfo("link: up\n");
    }
    const bool new_run = from.boot != link_peer_boot;
    link_peer_boot = from.boot;
    if (hub) link_peer = src;
    larecomp::friends::Id id{};
    uint8_t type = 0;
    const uint8_t* what = nullptr;
    size_t len = 0;
    if (kind == link::Kind::kAlive) {
      // The hub answers each one. The spoke speaks again at once to a new run of the hub, which otherwise
      // would hear it only with the next keepalive.
      if (hub || new_run) link_alive();
    } else if (hub && kind == link::Kind::kMember) {
      link_take_member(body, now);
    } else if (hub && kind == link::Kind::kFromPlayer) {
      if (!link::UnpackPlayer(body, true, id, type, what, len)) return;
      const auto at = link_members.find(id);
      if (at == link_members.end() || !at->second.messages.Take(link::kMessagesPerPlayer, now)) return;
      if (!link_budget.Take(link::kPacketsPerSecond, now)) return;
      friends_serve(id, type, what, len, now, [&](uint8_t out_type, const void* out, size_t out_size) {
        const std::vector<uint8_t> packed = link::PackPlayer(id, out_type, out, out_size);
        link_send(link::Kind::kToPlayer, packed.data(), packed.size());
      });
    } else if (!hub && kind == link::Kind::kToPlayer) {
      if (!link::UnpackPlayer(body, false, id, type, what, len)) return;
      // Only to a player here, still the one who wrote.
      const auto at = link_players.find(id);
      if (at == link_players.end()) return;
      Peer* p = peer_by_addr(at->second.addr);
      larecomp::friends::Id still{};
      if (!p || !friend_id(*p, now, still) || still != id) return;
      hint_join(*p, type, what, len);
      std::vector<uint8_t> out(sizeof(MsgHeader) + len);
      auto* h = reinterpret_cast<MsgHeader*>(out.data());
      h->magic = kMagic;
      h->version = kProtocolVersion;
      h->type = type;
      std::memcpy(out.data() + sizeof(MsgHeader), what, len);
      send_to(out.data(), static_cast<int>(out.size()), at->second.addr);
    }
  };

  // Once a turn of the main loop: the spoke's socket and keepalive, and whether the other end still answers.
  auto link_tick = [&](int64_t now) {
    if (!link_end) return;
    const bool hub = link_end->role() == link::Role::kHub;
    if (link_up && now - link_heard > link::kDownAfterMs) {
      link_up = false;
      link_quiet_since = now;
      g_status_link.store(hub ? 1 : 3);
      LogInfo("link: down; friends are this relay's own\n");
    }
    if (!hub && !link_up && now - link_quiet_since > 30000)
      link_complain("no answer from the hub; check link_hub, the key and both clocks");
    const int64_t stale = larecomp::friends::kStateStaleMs;
    for (auto it = link_members.begin(); it != link_members.end();)
      it = now - it->second.heard > stale ? link_members.erase(it) : std::next(it);
    for (auto it = link_guests.begin(); it != link_guests.end();)
      it = now - it->second.second > stale ? link_guests.erase(it) : std::next(it);
    for (auto it = here_heard.begin(); it != here_heard.end();)
      it = now - it->second > stale ? here_heard.erase(it) : std::next(it);
    for (auto it = link_players.begin(); it != link_players.end();)
      it = now - it->second.heard > stale ? link_players.erase(it) : std::next(it);
    for (auto it = link_rooms_told.begin(); it != link_rooms_told.end();)
      it = now - it->second > stale ? link_rooms_told.erase(it) : std::next(it);
    if (hub) return;
    // A silent hub may have handed over to a new process behind the same address: a new port reaches it.
    if (link_sock != INVALID_SOCKET && now - (std::max)(link_heard, link_opened) > link::kNewSocketAfterMs)
      link_close();
    if (link_sock == INVALID_SOCKET) {
      link_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
      if (link_sock == INVALID_SOCKET) return;
#ifndef _WIN32
      if (link_sock >= FD_SETSIZE) {  // select() cannot watch it
        link_close();
        return;
      }
#endif
      // A picture or a long list comes as a burst of packets, read once a turn of the loop.
      const int buffer = 4 * 1024 * 1024;
      setsockopt(link_sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
      setsockopt(link_sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
#ifdef _WIN32
      u_long nonblock = 1;
      ioctlsocket(link_sock, FIONBIO, &nonblock);
#else
      fcntl(link_sock, F_SETFL, fcntl(link_sock, F_GETFL, 0) | O_NONBLOCK);
#endif
      if (connect(link_sock, reinterpret_cast<const sockaddr*>(&link_hub), sizeof(link_hub)) != 0) {
        link_close();
        return;
      }
      link_opened = now;
      link_sent = 0;
    }
    if (now - link_sent >= link::kAliveEveryMs) {
      link_sent = now;
      link_alive();
    }
    uint8_t in[2048];
    for (int i = 0; i < 256; ++i) {
      const int got = static_cast<int>(recv(link_sock, reinterpret_cast<char*>(in), sizeof(in), 0));
      if (got < 0) break;
      link_receive(in, static_cast<size_t>(got), link_hub);
    }
  };

  // A chat message from a game: its own line, or the ack of a delivered one.
  auto chat_message = [&](uint8_t type, const uint8_t* body, size_t len, const sockaddr_in& src) {
    Peer* sp = peer_by_addr(src);  // only an address that echoed a ping
    if (!sp) return;
    const int64_t now = NowMs();
    if (type == larecomp::chat::kChatDeliverAck) {
      larecomp::chat::AckBody ack{};
      if (len != sizeof(ack)) return;
      std::memcpy(&ack, body, sizeof(ack));
      sp->chat_out.Ack(ack.id);
      chat_tick(*sp, now);  // the next queued line, if any
      return;
    }
    larecomp::chat::SendBody head{};
    if (len < sizeof(head)) return;
    std::memcpy(&head, body, sizeof(head));
    if (head.len > larecomp::chat::kTextMax || len != sizeof(head) + head.len) return;
    const std::string_view text(reinterpret_cast<const char*>(body + sizeof(head)), head.len);
    const auto result = sp->chat_in.Take(head.seq, text, now);
    if (result == larecomp::chat::Intake::Result::kTooFast) return;
    uint8_t out[sizeof(MsgHeader) + sizeof(larecomp::chat::AckBody)];
    chat_header(out, larecomp::chat::kChatSendAck);
    const larecomp::chat::AckBody ack{head.seq};
    std::memcpy(out + sizeof(MsgHeader), &ack, sizeof(ack));
    send_to(out, static_cast<int>(sizeof(out)), src);
    if (result != larecomp::chat::Intake::Result::kForward) return;

    // The sender is named here, from what it registered with, never by the line.
    ChatLine line;
    const std::string_view tag(sp->info.gamertag, strnlen(sp->info.gamertag, sizeof(sp->info.gamertag)));
    const bool usable = larecomp::chat::ValidName(tag) && !larecomp::chat::ReadsAsServer(tag);
    const std::string_view name = usable ? tag : std::string_view("Player");
    std::memcpy(line.name, name.data(), name.size());
    line.text.assign(text);
    for (auto& [sid, pr] : peers) {
      if (!are_together(*sp, pr)) {
        if (pr.early.size() < larecomp::chat::kQueueMax)
          if (const auto since = linked_since(*sp, pr, now)) pr.early.push_back({sp->sid, since, line});
        continue;
      }
      chat_queue(pr, line, now);
      chat_tick(pr, now);
    }
  };

  // "active": advertised host with proof of a live session; "idle": advertised
  // but no sign of one (its game left the session, or nobody searched lately);
  // "": not a host.
  auto host_state = [&](const Peer& p, int64_t now,
                        const RoomSizes& sizes) -> const char* {
    if (!p.info.is_host) return "";
    if (p.lan_reply_ms != 0 && now - p.lan_reply_ms <= kHostReplyTtlMs) return "active";
    auto it = sizes.find(p.room);
    if (it != sizes.end() && it->second >= 2) return "active";
    return "idle";
  };

  // A line under the server's own name, for every player of a room (0: of all rooms). It is queued at
  // once; the first sends go out kSayBatch at a time, so a full server is not one burst of datagrams.
  int64_t say_until = 0;  // while batches are waiting, the loop wakes sooner
  auto say = [&](const std::string& text, uint32_t room, int64_t now) {
    ChatLine line;
    std::memcpy(line.name, larecomp::chat::kServerName.data(), larecomp::chat::kServerName.size());
    line.text = text;
    SayResult result;
    const auto sizes = room_sizes();
    for (auto& [sid, pr] : peers) {
      if (room && pr.room != room) continue;
      if (!chat_queue(pr, line, now)) continue;
      const int64_t hold = now + result.players / kSayBatch * SayEveryMs();
      pr.chat_hold_ms = hold;
      say_until = (std::max)(say_until, hold);
      ++result.players;
      const auto at = sizes.find(pr.room);
      if ((at != sizes.end() && at->second >= 2) || std::strcmp(host_state(pr, now, sizes), "active") == 0)
        ++result.in_sessions;
      chat_tick(pr, now);
    }
    char to[64] = "all";
    if (room) std::snprintf(to, sizeof(to), "%s", VipStr(room).c_str());
    LogInfo("say: room=%s players=%d in_sessions=%d text=\"%s\"\n", to, result.players, result.in_sessions,
            text.c_str());
    return result;
  };

  bool drain_started = false;
  int64_t drain_deadline = 0;
  std::vector<Peer*> broadcast_targets;
  uint32_t broadcast_mark = 0;
  int64_t last_shadow_log = NowMs();
  auto find_recent_search = [&](Peer& searcher, int64_t now,
                                int64_t* sent_ms) -> Peer::ShadowSearchSlot* {
    Peer::ShadowSearchSlot* best = nullptr;
    for (auto& slot : searcher.shadow_search) {
      if (slot.sent_ms == 0) continue;
      const int64_t age = now - slot.sent_ms;
      if (age < 0 || age > kSearchReplyDelayMaxMs) continue;
      if (!best || slot.sent_ms > best->sent_ms) best = &slot;
    }
    if (best && sent_ms) *sent_ms = best->sent_ms;
    return best;
  };
  for (;;) {
    if (g_stop_requested) break;
    if (g_signal_drain) {
      g_signal_drain = 0;
      RequestDrain();
    }
    if (g_drain_active.load() && !drain_started) {
      drain_started = true;
      int max_sec = 4 * 3600;
      {
        std::lock_guard<std::mutex> lk(g_ident_mtx);
        max_sec = g_ident.drain_max_sec;
      }
      drain_deadline = NowMs() + static_cast<int64_t>(max_sec) * 1000;
      LogInfo("drain: no longer announcing; serving %zu peer(s), max %d s\n", peers.size(), max_sec);
      say(kRestartLine, 0, NowMs());
    }
    poll_vip_blocks(NowMs());
    // Block until a packet arrives (instant wake -> no fixed poll latency) or a
    // short timeout fires so the sweep/stats still run when idle.
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(sock, &rfds);
    socket_t widest = sock;
    link_tick(NowMs());
    if (link_sock != INVALID_SOCKET) {
      FD_SET(link_sock, &rfds);
      widest = (std::max)(widest, link_sock);
    }
    timeval tv;
    tv.tv_sec = 0;
    // 250 ms; none while packets still wait here
    tv.tv_usec = rx_count ? 0 : (NowMs() <= say_until + SayEveryMs() ? 10000 : 250000);
    int sel = select(static_cast<int>(widest) + 1, &rfds, nullptr, nullptr, &tv);

    if ((sel > 0 && FD_ISSET(sock, &rfds)) || rx_count) {
      // Drain the whole receive queue this wake so a burst can't sit in the
      // kernel buffer adding latency. Cap so housekeeping stays responsive.
      int since_fill = 0;
      for (int drained = 0; drained < 8192; ++drained) {
        if (rx_count == 0 || since_fill >= kRxRefillEvery) {
          rx_fill();
          since_fill = 0;
        }
        if (rx_count == 0) break;
        ++since_fill;
        const sockaddr_in src = rx_meta[rx_head].src;
        const int n = rx_meta[rx_head].n;
        rbuf = rx_data.data() + rx_head * kRxSlotBytes;
        rx_head = (rx_head + 1) % kRxSlots;
        --rx_count;
        ++rx_packets;
        try {
#ifdef LARECOMP_RELAY_TESTING
          if (g_test_packet_hook && n >= static_cast<int>(sizeof(MsgHeader)))
            g_test_packet_hook(reinterpret_cast<const MsgHeader*>(rbuf)->type);
#endif
        // Admin enforcement: drop anything from a banned or freshly-kicked IP.
        {
          uint32_t sip = src.sin_addr.s_addr;
          // Told why, in answer to its register only (larger than the notice).
          auto refuse = [&](larecomp::vote::Reason reason, int64_t left_ms) {
            if (n < static_cast<int>(sizeof(RegisterMsg))) return;
            const auto* h = reinterpret_cast<const MsgHeader*>(rbuf);
            const auto type = static_cast<MsgType>(h->type);
            if (h->magic == kMagic && h->version == kProtocolVersion &&
                (type == MsgType::kRegister || type == MsgType::kHeartbeat))
              notice(reason, address_notice_id, left_ms, src);
          };
          if (banned_ips.count(sip)) {
            refuse(larecomp::vote::Reason::kRelayBan, 0);
            continue;
          }
          auto kc = kick_until.find(sip);
          if (kc != kick_until.end()) {
            const int64_t left = kc->second - NowMs();
            if (left > 0) {
              refuse(larecomp::vote::Reason::kRelayKick, left);
              continue;
            }
            kick_until.erase(kc);
          }
        }
        if (n < static_cast<int>(sizeof(MsgHeader)))
          continue;
        auto* hdr = reinterpret_cast<MsgHeader*>(rbuf);
        if (hdr->magic != kMagic || hdr->version != kProtocolVersion)
          continue;

        if (hdr->type == larecomp::relay_link::kType) {
          // A spoke hears its hub on the link's own socket only.
          if (link_end && link_end->role() == larecomp::relay_link::Role::kHub)
            link_receive(reinterpret_cast<const uint8_t*>(rbuf), static_cast<size_t>(n), src);
          continue;
        }

        // Nick check: hello -> challenge, proof -> ack. Stateless until a
        // proof checks out; same per-IP budget as the queries below.
        if (hdr->type == larecomp::identity::kHello || hdr->type == larecomp::identity::kProof) {
          namespace ident = larecomp::identity;
          const bool hello = hdr->type == ident::kHello;
          if (n != static_cast<int>(hello ? sizeof(ident::HelloMsg) : sizeof(ident::ProofMsg)))
            continue;
          const int64_t sec = NowMs() / 1000;
          auto& rate = identity_rate[src.sin_addr.s_addr];
          if (rate.first != sec) rate = {sec, 0};
          if (++rate.second > kIdentityQueriesPerSec || stateless_over(sec)) continue;
          if (identity_rate.size() > 4096) identity_rate.clear();

          Identity id;
          {
            std::lock_guard<std::mutex> lk(g_ident_mtx);
            id = g_ident;
          }
          const int64_t epoch = ident::NowUnix() / ident::kNonceEpochSec;
          if (hello) {
            const auto* q = reinterpret_cast<const ident::HelloMsg*>(rbuf);
            ident::ChallengeMsg a{};
            a.hdr.magic = kMagic;
            a.hdr.version = kProtocolVersion;
            a.hdr.type = ident::kChallenge;
            a.token = q->token;
            a.enforced = id.id_enforce ? 1 : 0;
            challenge_nonce(src.sin_addr.s_addr, epoch, a.nonce);
            std::memcpy(a.master_pubkey, id.id_master_key, 32);
            a.master_port = id.id_master_port;
            std::snprintf(a.master_host, sizeof(a.master_host), "%s", id.id_master_host.c_str());
            send_to(&a, static_cast<int>(sizeof(a)), src);
            continue;
          }
          const auto* q = reinterpret_cast<const ident::ProofMsg*>(rbuf);
          ident::ProofAckMsg a{};
          a.hdr.magic = kMagic;
          a.hdr.version = kProtocolVersion;
          a.hdr.type = ident::kProofAck;
          a.token = q->token;
          const std::string nick = ident::TicketNick(q->ticket);
          uint8_t nonce_now[16], nonce_prev[16];
          challenge_nonce(src.sin_addr.s_addr, epoch, nonce_now);
          challenge_nonce(src.sin_addr.s_addr, epoch - 1, nonce_prev);
          const std::string relay = ident::NickFromField(q->relay, sizeof(q->relay));
          auto named = [&](const std::vector<std::string>& v) {
            return std::find(v.begin(), v.end(), relay) != v.end();
          };
          uint8_t pub[32];
          std::memcpy(pub, q->ticket.body.pubkey, 32);
          uint8_t sig[64];
          std::memcpy(sig, q->sig, 64);
          if (!id.id_enforce) {
            a.status = ident::kProofNotEnforced;
          } else if (crypto_verify16(q->nonce, nonce_now) != 0 &&
                     crypto_verify16(q->nonce, nonce_prev) != 0) {
            a.status = ident::kProofBadNonce;
          } else if (!named(local_names) && !named(id.id_names)) {
            a.status = ident::kProofWrongRelay;
          } else if (!ident::CheckTicket(id.id_master_key, q->ticket, ident::NowUnix())) {
            a.status = int64_t(q->ticket.body.expires) <= ident::NowUnix() ? ident::kProofExpired
                                                                         : ident::kProofBadTicket;
          } else if (!ident::CheckSignature(sig, pub, ident::ProofMessage(q->nonce, q->relay, q->ticket))) {
            a.status = ident::kProofBadSignature;
          } else {
            a.status = ident::kProofOk;
            a.admit_sec = static_cast<uint32_t>(ident::kAdmitSec);
            if (admitted.size() > 65536) admitted.clear();
            auto& until = admitted[{src.sin_addr.s_addr, ident::NormalizeNick(nick)}];
            if (proven.size() > 65536) proven.clear();
            Proof& proof = proven[{src.sin_addr.s_addr, ident::NormalizeNick(nick)}];
            std::copy_n(pub, larecomp::friends::kIdSize, proof.id.begin());
            proof.ticket = q->ticket;
            if (until < NowMs()) {
              char ip[64];
              IpToStr(src.sin_addr.s_addr, ip, sizeof(ip));
              LogInfo("nick \"%s\" verified from %s (key %s)\n", Safe(q->ticket.body.nick).c_str(),
                      larecomp::online::LogAddress(ip, g_log_full_addresses.load()).c_str(),
                      ident::Fingerprint(pub).c_str());
            }
            until = NowMs() + ident::kAdmitSec * 1000;
          }
          if (a.status != ident::kProofOk && a.status != ident::kProofNotEnforced) {
            char ip[64];
            IpToStr(src.sin_addr.s_addr, ip, sizeof(ip));
            LogInfo("nick proof for \"%s\" from %s refused (status %u, signed for \"%s\")\n",
                    Safe(q->ticket.body.nick).c_str(),
                    larecomp::online::LogAddress(ip, g_log_full_addresses.load()).c_str(), unsigned(a.status),
                    larecomp::online::LogAddress(Safe(q->relay).c_str(), g_log_full_addresses.load()).c_str());
          }
          send_to(&a, static_cast<int>(sizeof(a)), src);
          continue;
        }

        // Server browser: details and rooms. Stateless like the identity
        // queries below, and on the same per-IP budget.
        if (hdr->type == larecomp::browser::kDetailsQuery || hdr->type == larecomp::browser::kRoomsQuery) {
          namespace br = larecomp::browser;
          const bool details = hdr->type == br::kDetailsQuery;
          if (n != static_cast<int>(details ? sizeof(br::DetailsMsg) : sizeof(br::RoomsMsg)))
            continue;  // a query is as large as its answer
          const int64_t sec = NowMs() / 1000;
          auto& rate = identity_rate[src.sin_addr.s_addr];
          if (rate.first != sec) rate = {sec, 0};
          if (++rate.second > kIdentityQueriesPerSec || stateless_over(sec)) continue;
          if (identity_rate.size() > 4096) identity_rate.clear();

          const int64_t now_ms = NowMs();
          const auto sizes = room_sizes();
          if (details) {
            const auto* q = reinterpret_cast<const br::DetailsMsg*>(rbuf);
            br::DetailsMsg a{};
            a.hdr.magic = kMagic;
            a.hdr.version = kProtocolVersion;
            a.hdr.type = br::kDetails;
            a.token = q->token;
            a.proof = br::ListingProof(g_secret, q->token);
            int rooms = 0;
            for (const auto& kv : peers)
              if (std::strcmp(host_state(kv.second, now_ms, sizes), "active") == 0) ++rooms;
            a.players = static_cast<uint16_t>(peers.size() > 65535 ? 65535 : peers.size());
            a.rooms = static_cast<uint16_t>(rooms);
            a.relay_port = port;
            {
              std::lock_guard<std::mutex> lk(g_ident_mtx);
              a.icon_size = static_cast<uint32_t>(g_icon.size());
              a.icon_crc = g_icon_crc;
              std::snprintf(a.name, sizeof(a.name), "%s", g_server_name.c_str());
              std::snprintf(a.description, sizeof(a.description), "%s", g_ident.description.c_str());
              std::snprintf(a.region, sizeof(a.region), "%s", g_ident.region.c_str());
              std::snprintf(a.tags, sizeof(a.tags), "%s", g_ident.tags.c_str());
              if (g_ident.id_enforce) a.flags |= larecomp::identity::kRelayVerifiedNicks;
              if (g_http_bound)
                a.http_port = g_ident.public_http_port ? g_ident.public_http_port
                                                       : static_cast<uint16_t>(port + 1);
            }
            {
              const auto mods = ModsSnapshot();
              a.mods_required = static_cast<uint8_t>(mods->required > 255 ? 255 : mods->required);
              a.mods_optional = static_cast<uint8_t>(mods->optional > 255 ? 255 : mods->optional);
              a.mods_crc = mods->crc;
            }
            send_to(&a, static_cast<int>(sizeof(a)), src);
          } else {
            const auto* q = reinterpret_cast<const br::RoomsMsg*>(rbuf);
            // Every advertised host, live ones first, then by vip so pages
            // stay in the same order between queries.
            std::vector<const Peer*> hosts;
            for (const auto& kv : peers)
              if (kv.second.info.is_host) hosts.push_back(&kv.second);
            std::vector<std::pair<bool, const Peer*>> order;
            for (const Peer* h : hosts)
              order.push_back({std::strcmp(host_state(*h, now_ms, sizes), "active") == 0, h});
            std::sort(order.begin(), order.end(), [](const auto& x, const auto& y) {
              if (x.first != y.first) return x.first;
              return x.second->virtual_ip < y.second->virtual_ip;
            });
            br::RoomsMsg a{};
            a.hdr.magic = kMagic;
            a.hdr.version = kProtocolVersion;
            a.hdr.type = br::kRooms;
            a.token = q->token;
            a.page = q->page;
            a.total = static_cast<uint16_t>(order.size() > 65535 ? 65535 : order.size());
            const size_t first = static_cast<size_t>(q->page) * br::kRoomsPerPage;
            for (size_t i = first; i < order.size() && a.count < br::kRoomsPerPage; ++i) {
              const Peer& h = *order[i].second;
              br::Room& r = a.rooms[a.count++];
              r.host_vip = h.virtual_ip;
              r.host_rtt_ms = h.rtt_ms < 0 ? 0xFFFF : static_cast<uint16_t>(h.rtt_ms > 0xFFFE ? 0xFFFE : h.rtt_ms);
              const int cur = players_with(h);
              r.cur_players = static_cast<uint8_t>(cur > 255 ? 255 : cur);
              r.max_players = room_limit(h.info.max_players);
              r.flags = order[i].first ? br::kRoomActive : 0;
              std::snprintf(r.gamertag, sizeof(r.gamertag), "%s", Safe(h.info.gamertag).c_str());
              if (h.info.name[0]) std::snprintf(r.name, sizeof(r.name), "%s", Safe(h.info.name).c_str());
              const int props = h.info.prop_count < br::kRoomProps ? h.info.prop_count : br::kRoomProps;
              for (int k = 0; k < props && r.prop_count < br::kRoomProps; ++k) {
                if (larecomp::online_version::IsReservedProp(h.info.props[k].id)) continue;
                br::Prop& prop = r.props[r.prop_count++];
                prop.id = h.info.props[k].id;
                prop.value = h.info.props[k].value;
              }
            }
            send_to(&a, static_cast<int>(sizeof(a)), src);
          }
          continue;
        }

        // Online version range (types 33/34): query and answer have one size.
        // An old relay ignores it; a new one answers its effective range.
        if (hdr->type == larecomp::browser::kOnlineVersionQuery) {
          namespace br = larecomp::browser;
          if (n != static_cast<int>(sizeof(br::OnlineVersionMsg))) continue;
          const int64_t sec = NowMs() / 1000;
          auto& rate = identity_rate[src.sin_addr.s_addr];
          if (rate.first != sec) rate = {sec, 0};
          if (++rate.second > kIdentityQueriesPerSec || stateless_over(sec)) continue;
          if (identity_rate.size() > 4096) identity_rate.clear();
          const auto* q = reinterpret_cast<const br::OnlineVersionMsg*>(rbuf);
          br::OnlineVersionMsg a{};
          a.hdr.magic = kMagic;
          a.hdr.version = kProtocolVersion;
          a.hdr.type = br::kOnlineVersion;
          a.token = q->token;
          {
            std::lock_guard<std::mutex> lk(g_ident_mtx);
            a.min_version = g_ident.online_version_min;
            a.max_version = g_ident.online_version_max;
          }
          send_to(&a, static_cast<int>(sizeof(a)), src);
          continue;
        }

        // Target hint: the browser on this IP picked a host; the game's next
        // host list starts with it. Same budget as the queries above; the ack
        // is the query itself, so it never amplifies.
        if (hdr->type == larecomp::browser::kTargetHint) {
          namespace br = larecomp::browser;
          if (n != static_cast<int>(sizeof(br::TargetHintMsg)))
            continue;
          const int64_t sec = NowMs() / 1000;
          auto& rate = identity_rate[src.sin_addr.s_addr];
          if (rate.first != sec) rate = {sec, 0};
          if (++rate.second > kIdentityQueriesPerSec || stateless_over(sec)) continue;
          if (identity_rate.size() > 4096) identity_rate.clear();

          br::TargetHintMsg a = *reinterpret_cast<const br::TargetHintMsg*>(rbuf);
          const uint32_t sip = src.sin_addr.s_addr;
          if (a.host_vip == 0) {
            target_hints.erase(sip);
          } else {
            if (target_hints.size() > 4096) target_hints.clear();
            auto& th = target_hints[sip];
            // Log only a change, not every resend of the same pick.
            if (th.first != a.host_vip) {
              char ip[64];
              IpToStr(sip, ip, sizeof(ip));
              LogInfo("target hint from %s: %s\n", larecomp::online::LogAddress(ip, g_log_full_addresses.load()).c_str(), VipStr(a.host_vip).c_str());
            }
            th = {a.host_vip, NowMs() + kTargetHintMs};
          }
          a.hdr.type = br::kTargetHint;
          send_to(&a, static_cast<int>(sizeof(a)), src);
          continue;
        }

        // Server identity (name / player count / icon). Stateless: no peer is
        // created or touched, and nothing is counted as a drop.
        if (hdr->type == kInfoQueryType || hdr->type == kIconQueryType) {
          const bool info = hdr->type == kInfoQueryType;
          if (n != static_cast<int>(info ? sizeof(InfoMsg) : sizeof(IconChunkMsg)))
            continue;  // a query is as large as its answer
          const int64_t sec = NowMs() / 1000;
          auto& rate = identity_rate[src.sin_addr.s_addr];
          if (rate.first != sec) rate = {sec, 0};
          if (++rate.second > kIdentityQueriesPerSec || stateless_over(sec)) continue;
          if (identity_rate.size() > 4096) identity_rate.clear();

          if (info) {
            const auto* q = reinterpret_cast<const InfoMsg*>(rbuf);
            InfoMsg a{};
            a.hdr.magic = kMagic;
            a.hdr.version = kProtocolVersion;
            a.hdr.type = kInfoType;
            a.token = q->token;
            const int64_t now_ms = NowMs();
            const auto sizes = room_sizes();
            int sessions = 0;
            for (const auto& kv : peers)
              if (std::strcmp(host_state(kv.second, now_ms, sizes), "active") == 0) ++sessions;
            a.players = static_cast<uint16_t>(peers.size() > 65535 ? 65535 : peers.size());
            a.sessions = static_cast<uint16_t>(sessions);
            {
              std::lock_guard<std::mutex> lk(g_ident_mtx);
              a.icon_size = static_cast<uint32_t>(g_icon.size());
              a.icon_crc = g_icon_crc;
              std::snprintf(a.name, sizeof(a.name), "%s", g_server_name.c_str());
            }
            send_to(&a, static_cast<int>(sizeof(a)), src);
          } else {
            const auto* q = reinterpret_cast<const IconChunkMsg*>(rbuf);
            IconChunkMsg a{};
            a.hdr.magic = kMagic;
            a.hdr.version = kProtocolVersion;
            a.hdr.type = kIconChunkType;
            {
              std::lock_guard<std::mutex> lk(g_ident_mtx);
              // Only for the icon the asker was told about; a stale crc (the
              // icon changed meanwhile) gets nothing and the client starts over.
              if (g_icon.empty() || q->crc != g_icon_crc || q->offset >= g_icon.size()) continue;
              a.crc = g_icon_crc;
              a.offset = q->offset;
              a.total = static_cast<uint32_t>(g_icon.size());
              const size_t left = g_icon.size() - q->offset;
              a.len = static_cast<uint16_t>(left < kIconChunkBytes ? left : kIconChunkBytes);
              std::memcpy(a.data, g_icon.data() + q->offset, a.len);
            }
            send_to(&a, static_cast<int>(sizeof(a)), src);
          }
          continue;
        }

        if (hdr->type == larecomp::friends::kSync || hdr->type == larecomp::friends::kAction ||
            hdr->type == larecomp::friends::kProfileGet || hdr->type == larecomp::friends::kProfile) {
          friends_message(hdr->type, rbuf + sizeof(MsgHeader), static_cast<size_t>(n) - sizeof(MsgHeader), src);
          continue;
        }

        if (hdr->type == larecomp::vote::kFromGame &&
            larecomp::market::IsMarket(rbuf + sizeof(MsgHeader), static_cast<size_t>(n) - sizeof(MsgHeader))) {
          market_message(rbuf + sizeof(MsgHeader), static_cast<size_t>(n) - sizeof(MsgHeader), src);
          continue;
        }

        if (hdr->type == larecomp::vote::kFromGame) {
          vote_message(rbuf + sizeof(MsgHeader), static_cast<size_t>(n) - sizeof(MsgHeader), src);
          continue;
        }

        if (hdr->type == larecomp::chat::kChatSend || hdr->type == larecomp::chat::kChatDeliverAck) {
          chat_message(hdr->type, rbuf + sizeof(MsgHeader), static_cast<size_t>(n) - sizeof(MsgHeader), src);
          continue;
        }

        switch (static_cast<MsgType>(hdr->type)) {
          case MsgType::kRegister:
          case MsgType::kHeartbeat: {
            if (n >= static_cast<int>(sizeof(RegisterMsg))) {
              auto* m = reinterpret_cast<RegisterMsg*>(rbuf);
              SanitizeSession(m->session);
              const bool is_register = static_cast<MsgType>(hdr->type) == MsgType::kRegister;
              const int64_t now = NowMs();
              const uint64_t akey = KeyOf(src);
              const uint64_t sid =
                  m->session.session_id ? m->session.session_id : (0x8000000000000000ull | akey);
              if (!version_allowed(src, m->session, now)) break;
              {
                auto mr = move_refused.find(akey);
                if (mr != move_refused.end()) {
                  if (now < mr->second) break;  // claimed a live game's session id
                  move_refused.erase(mr);
                }
                auto ct = contested.find(akey);
                if (ct != contested.end()) {
                  if (now >= ct->second.second)
                    contested.erase(ct);
                  else if (sid != ct->second.first)
                    break;  // this address belongs to the game that came back
                }
              }
              Peer* at = peer_by_addr(src);
              if (at && at->sid == sid) {
                accept_register(src, m->session, is_register, false);
                break;
              }
              if (at) {
                // Same ip:port, another session id: a new game process there,
                // or a forged packet. The address already answered pings.
                auto rp = replaced.find(akey);
                if (rp != replaced.end() && now - rp->second.when_ms < kReplacedMemoryMs &&
                    rp->second.old_sid == sid) {
                  // The game this address carried before is still running.
                  replaced.erase(rp);
                  remove_peer(at->sid, "replacement undone: the first game is still there");
                  contested[akey] = {sid, now + kContestedMs};
                  accept_register(src, m->session, is_register, false);
                  break;
                }
                if (now - at->last_hb_ms < kIncumbentFreshMs) {
                  if (now - last_incumbent_log >= 2000) {
                    last_incumbent_log = now;
                    LogInfo("register from %s ignored: another game there (%s gt=\"%s\") is alive\n",
                            AddrStr(src).c_str(), VipStr(at->virtual_ip).c_str(),
                            Safe(at->info.gamertag).c_str());
                  }
                  break;
                }
                // That game process is gone.
                Replaced r;
                r.old_sid = at->sid;
                r.old_vip = at->virtual_ip;
                r.when_ms = now;
                remove_peer(r.old_sid, "replaced by a new game on the same address");
                replaced[akey] = r;
                accept_register(src, m->session, is_register, false);
                break;
              }
              pend(src, m->session, is_register, now);
            }
            break;
          }
          case MsgType::kPong: {
            if (n >= static_cast<int>(sizeof(PingMsg))) {
              auto* pm = reinterpret_cast<PingMsg*>(rbuf);
              Peer* p = peer_by_addr(src);
              if (p && p->ping_token == pm->token) {
                p->rtt_ms = static_cast<int>(NowMs() - p->ping_sent_ms);
                p->last_seen_ms = NowMs();
              } else {
                // An unknown address proving it receives what we send.
                auto pe = pending.find(KeyOf(src));
                if (pe != pending.end() && pe->second.token == pm->token) {
                  const Pending proven = pe->second;
                  erase_pending(pe);
                  accept_register(src, proven.info, proven.is_register, true);
                }
              }
            }
            break;
          }
          case MsgType::kUnregister: {
            // Only the session itself, from its own address, may leave.
            if (n < static_cast<int>(sizeof(RegisterMsg))) break;
            const auto* m = reinterpret_cast<const RegisterMsg*>(rbuf);
            Peer* p = peer_by_addr(src);
            if (p && m->session.session_id == p->sid) remove_peer(p->sid, "unregistered");
            break;
          }
          case MsgType::kQuery: {
            // Host list in ONE datagram (cap so it never fragments). Lobby
            // browse only -- not the game-data path, and not what System Link
            // uses to find games (that is the LAN broadcast on port 1001).
            uint8_t out[sizeof(ListMsg) + kRoomListMax * sizeof(SessionInfo)];
            auto* lm = reinterpret_cast<ListMsg*>(out);
            lm->hdr.magic = kMagic;
            lm->hdr.version = kProtocolVersion;
            lm->hdr.type = static_cast<uint8_t>(MsgType::kList);
            // Only registered peers get the list (a small query must not buy a
            // large answer for a forged address), and only a few times a second.
            Peer* requester = peer_by_addr(src);
            if (!requester) break;
            {
              const int64_t sec = NowMs() / 1000;
              if (requester->query_sec != sec) {
                requester->query_sec = sec;
                requester->query_n = 0;
              }
              if (++requester->query_n > kQueriesPerPeerPerSec) break;
            }
            const uint64_t self = requester->sid;
            int count = 0;
            auto add = [&](const Peer& pr) {
              // Advertise the REAL current player count = the peers in this host's
              // room that have stayed (the client only knows its own tally).
              SessionInfo si = pr.info;
              StripReservedSessionProps(si);
              si.max_players = room_limit(si.max_players);
              const int cur = players_with(pr);
              si.cur_players = static_cast<uint8_t>(cur > 255 ? 255 : cur);
              si.host_ip = 0;  // players' real IPs are not handed out (the client never uses it)
              std::memcpy(out + sizeof(ListMsg) + count * sizeof(SessionInfo), &si,
                          sizeof(SessionInfo));
              ++count;
            };
            // The host the browser on this IP picked goes first: the list only
            // holds kRoomListMax hosts, so with more it might not show up.
            bool has_hint = false;
            uint64_t hinted = 0;
            auto th = target_hints.find(src.sin_addr.s_addr);
            if (th != target_hints.end()) {
              if (NowMs() >= th->second.second) {
                target_hints.erase(th);
              } else {
                auto vs = vip_to_sid.find(th->second.first);
                auto hp = vs == vip_to_sid.end() ? peers.end() : peers.find(vs->second);
                if (hp != peers.end() && hp->second.info.is_host && hp->first != self) {
                  has_hint = true;
                  hinted = hp->first;
                  add(hp->second);
                }
              }
            }
            std::array<std::vector<const Peer*>, kRoomTiers> tiers;
            for (auto& [sid, pr] : peers) {
              if (!pr.info.is_host)
                continue;
              if (sid == self)
                continue;  // never return the requester's own session to itself
              if (has_hint && sid == hinted)
                continue;  // already first
              const int cur = players_with(pr);
              const int limit = room_limit(pr.info.max_players);
              tiers[limit && cur >= limit ? kRoomFull : cur > 1 ? kRoomActive : kRoomAlone]
                  .push_back(&pr);
            }
            // A turn only means something over an order that stays the same.
            for (auto& tier : tiers)
              std::sort(tier.begin(), tier.end(), [](const Peer* a, const Peer* b) {
                return a->virtual_ip < b->virtual_ip;
              });
            if (!requester->list_seeded) {
              requester->list_seeded = true;
              requester->list_turn = list_seed++;
            }
            for (const Peer* pr : PickRooms(tiers, static_cast<size_t>(kRoomListMax - count),
                                            requester->list_turn++))
              add(*pr);
            lm->count = static_cast<uint16_t>(count);
            send_to(out, static_cast<int>(sizeof(ListMsg) + count * sizeof(SessionInfo)), src);
            break;
          }
          case MsgType::kRelay: {
            if (n < static_cast<int>(sizeof(RelayMsg)))
              break;
            auto* rm = reinterpret_cast<RelayMsg*>(rbuf);
            uint16_t inner_len = rm->inner_len;
            if (inner_len > kMaxInner || n < static_cast<int>(sizeof(RelayMsg)) + inner_len)
              break;
            Peer* sp = peer_by_addr(src);
            if (!sp) {
              // Not identified yet: a game whose ip:port changed, or any game
              // right after a relay restart. Its next heartbeat (<= ~5 s)
              // identifies it with the vip it already has; minting a new peer
              // here would give it a second, wrong vip.
              ++drops_unknown_src;
              int64_t now = NowMs();
              if (now - last_unknown_log >= 2000) {
                last_unknown_log = now;
                LogInfo("relay from unidentified %s dropped, waiting for its heartbeat (%llu so far)\n",
                        AddrStr(src).c_str(), static_cast<unsigned long long>(drops_unknown_src));
              }
              break;
            }
            Peer& sender = *sp;
            const int64_t now = NowMs();
            sender.last_seen_ms = now;
            ++sender.rx_pkts;
            sender.rx_bytes += inner_len;
            bytes_in += inner_len;
            // FLOW-DIAG: log each unique (src vip, dst, port) once to reveal the
            // communication graph (is it a full mesh or a star through the host?).
            {
              uint64_t fk = (static_cast<uint64_t>(sender.virtual_ip & 0xFFFFFF) << 40) |
                            (static_cast<uint64_t>(rm->addr & 0xFFFFFF) << 16) |
                            static_cast<uint64_t>(rm->src_port);
              // Capped: a peer spraying made-up destinations must not grow it forever.
              if (seen_flows.size() < kMaxSeenFlows && seen_flows.insert(fk).second) {
                if (rm->addr == 0) {
                  LogInfo("FLOW %s -> BCAST port=%u room=%s\n", VipStr(sender.virtual_ip).c_str(),
                          rm->src_port, VipStr(sender.room).c_str());
                } else {
                  LogInfo("FLOW %s -> %s port=%u\n", VipStr(sender.virtual_ip).c_str(),
                          VipStr(rm->addr).c_str(), rm->src_port);
                }
              }
            }
            // Classify, count (before any drop, so the peaks show what peers
            // really send) and charge the budgets. Discovery broadcasts fan
            // out according to search_routing; unicasts to a peer that never
            // answered the sender are what a flood of one player looks like.
            const bool discovery = rm->src_port == kDiscoveryPort;
            const bool broadcast = rm->addr == 0;
            Peer* dstp = nullptr;
            bool answered = false;
            if (!broadcast) {
              auto vit = vip_to_sid.find(rm->addr);
              auto pit = vit == vip_to_sid.end() ? peers.end() : peers.find(vit->second);
              if (pit != peers.end()) {
                dstp = &pit->second;
                if (votes.HasKicks() && votes.Between(sender.sid, dstp->sid)) {
                  tell_kept_out(sender.sid, dstp->sid, now);
                  break;
                }
                if (!discovery && !can_link(sender, *dstp)) break;
                auto ds = dir_seen.find((static_cast<uint64_t>(dstp->virtual_ip) << 32) |
                                        sender.virtual_ip);
                answered = ds != dir_seen.end() && now - ds->second <= LinkTtlMs();
              }
            }
            if (broadcast && discovery && search_routing == SearchRouting::kShadow) {
              g_port1001_broadcasts.fetch_add(1, std::memory_order_relaxed);
              g_port1001_len_buckets[Port1001LenBucket(inner_len)].fetch_add(
                  1, std::memory_order_relaxed);
              const bool sender_host = host_peers.count(sender.virtual_ip) != 0;
              const size_t hosts = host_peers.size();
              if (sender_host)
                g_port1001_broadcasts_by_hosts.fetch_add(1, std::memory_order_relaxed);
              const bool other_hosts = hosts > (sender_host ? 1u : 0u);
              if (other_hosts)
                g_port1001_broadcasts_with_host.fetch_add(1, std::memory_order_relaxed);
              sender.last_search_ms = now;
              auto& slot = sender.shadow_search[sender.shadow_search_next];
              sender.shadow_search_next =
                  static_cast<uint8_t>((sender.shadow_search_next + 1) % kShadowSearchSlots);
              slot = Peer::ShadowSearchSlot{};
              slot.sent_ms = now;
            }
            bool cls[kClassCount] = {true, broadcast && discovery,
                                     dstp && !discovery && !answered};
            const int64_t sec = now / 1000;
            if (sender.win_sec != sec) {
              sender.win_sec = sec;
              for (auto& w : sender.win_pkts) w = 0;
            }
            for (int c = 0; c < kClassCount; ++c) {
              if (!cls[c]) continue;
              if (++sender.win_pkts[c] > sender.peak_pkts[c]) sender.peak_pkts[c] = sender.win_pkts[c];
            }
            int over = -1;
            if (!broadcast) {
              for (int c = 0; c < kClassCount; ++c) {
                if (!cls[c]) continue;
                if (over < 0 && !sender.budget[c].TakeCopies(lim_class[c], now, 1)) over = c;
              }
              if (over < 0 && lim_class[kClassIp] > 0 &&
                  !ip_budget[src.sin_addr.s_addr].TakeCopies(lim_class[kClassIp], now, 1))
                over = kClassIp;
            } else {
              // Charge the packet before scanning peers: a flooder over budget
              // costs one bucket check, not a walk of the sender's room or the
              // host list. Discovery is limited per packet; the rest is charged
              // per delivered copy.
              if (!sender.budget[kClassAll].TakeCopies(lim_class[kClassAll], now, 1)) over = kClassAll;
              if (over < 0 && cls[kClassDiscovery] &&
                  !sender.budget[kClassDiscovery].TakeCopies(lim_class[kClassDiscovery], now, 1))
                over = kClassDiscovery;
              if (over < 0 && lim_class[kClassIp] > 0 &&
                  !ip_budget[src.sin_addr.s_addr].TakeCopies(lim_class[kClassIp], now, 1))
                over = kClassIp;
              if (over < 0) {
                broadcast_targets.clear();
                if (++broadcast_mark == 0) ++broadcast_mark;
                const uint32_t room = sender.room;
                if (discovery) {
                  if (search_routing == SearchRouting::kHosts) {
                    // Only advertised hosts (and hosts inside their grace).
                    for (uint32_t hvip : host_peers) {
                      auto vs = vip_to_sid.find(hvip);
                      if (vs == vip_to_sid.end()) continue;
                      auto pit = peers.find(vs->second);
                      if (pit == peers.end()) continue;
                      Peer* pr = &pit->second;
#ifdef LARECOMP_RELAY_TESTING
                      g_test_bcast_peer_visits.fetch_add(1, std::memory_order_relaxed);
#endif
                      if (pr == &sender) continue;
                      if (!pr->info.is_host && pr->host_grace_until_ms <= now) continue;
                      broadcast_targets.push_back(pr);
                    }
                  } else {
                    // all and shadow route as the base did: every other peer.
                    for (auto& kv : peers) {
                      Peer* pr = &kv.second;
#ifdef LARECOMP_RELAY_TESTING
                      g_test_bcast_peer_visits.fetch_add(1, std::memory_order_relaxed);
#endif
                      if (pr == &sender) continue;
                      broadcast_targets.push_back(pr);
                    }
                  }
                } else {
                  // In-game broadcasts walk the sender's room only, plus any
                  // explicit join-handshake reach pairs outside it.
                  auto members = room_members.find(room);
                  if (members != room_members.end()) {
                    for (Peer* pr : members->second) {
#ifdef LARECOMP_RELAY_TESTING
                      g_test_bcast_peer_visits.fetch_add(1, std::memory_order_relaxed);
#endif
                      if (pr == &sender) continue;
                      pr->bcast_mark = broadcast_mark;
                      broadcast_targets.push_back(pr);
                    }
                  }
                  auto add_reach_peer = [&](uint32_t other_vip) {
                    if (other_vip == sender.virtual_ip) return;
                    auto vs = vip_to_sid.find(other_vip);
                    if (vs == vip_to_sid.end()) return;
                    auto pit = peers.find(vs->second);
                    if (pit == peers.end()) return;
                    Peer* pr = &pit->second;
                    if (pr == &sender || pr->room == room || !can_link(sender, *pr)) return;
                    if (pr->bcast_mark == broadcast_mark) return;
#ifdef LARECOMP_RELAY_TESTING
                    g_test_bcast_peer_visits.fetch_add(1, std::memory_order_relaxed);
#endif
                    pr->bcast_mark = broadcast_mark;
                    broadcast_targets.push_back(pr);
                  };
                  auto lr = lan_reach.find(sender.virtual_ip);
                  if (lr != lan_reach.end()) {
                    for (const auto& [other_vip, expiry] : lr->second)
                      if (now < expiry) add_reach_peer(other_vip);
                  }
                  auto br = bcast_reach.find(sender.virtual_ip);
                  if (br != bcast_reach.end()) {
                    for (const auto& [other_vip, expiry] : br->second)
                      if (now < expiry) add_reach_peer(other_vip);
                  }
                }
                if (votes.HasKicks())
                  std::erase_if(broadcast_targets,
                                [&](const Peer* pr) { return votes.Between(sender.sid, pr->sid) != nullptr; });
                const uint32_t copies =
                    static_cast<uint32_t>(broadcast_targets.empty() ? 1 : broadcast_targets.size());
                if (copies > 1 &&
                    !sender.budget[kClassAll].TakeRemainingCopies(lim_class[kClassAll], now, copies - 1))
                  over = kClassAll;
                if (over < 0 && copies > 1) {
                  if (lim_class[kClassIp] > 0 &&
                      !ip_budget[src.sin_addr.s_addr].TakeRemainingCopies(lim_class[kClassIp], now,
                                                                         copies - 1))
                    over = kClassIp;
                  else if (!fanout_budget.TakeCopies(lim_class[kClassFanout], now, copies))
                    over = kClassFanout;
                }
              }
            }
            if (over >= 0) {
              ++drops_rate;
              ++sender.over_budget[over];
#ifdef LARECOMP_RELAY_TESTING
              g_test_budget_drops[over].fetch_add(1, std::memory_order_relaxed);
#endif
              if (now - sender.last_budget_log_ms >= kBudgetLogMs) {
                sender.last_budget_log_ms = now;
                static const char* const kWhich[kClassCount] = {"peer", "discovery", "unanswered", "address",
                                                    "relay fan-out"};
                for (int c = 0; c < kClassCount; ++c) {
                  if (!sender.over_budget[c]) continue;
                  LogInfo("peer %s gt=\"%s\" over its %s budget: %llu packets dropped\n",
                          VipStr(sender.virtual_ip).c_str(), Safe(sender.info.gamertag).c_str(),
                          kWhich[c], static_cast<unsigned long long>(sender.over_budget[c]));
                  sender.over_budget[c] = 0;
                }
              }
              break;
            }
            // Build the deliver packet on the stack (no per-packet heap alloc),
            // tagged with the SENDER's virtual ip.
            uint8_t out[sizeof(RelayMsg) + kMaxInner];
            auto* dm = reinterpret_cast<RelayMsg*>(out);
            dm->hdr.magic = kMagic;
            dm->hdr.version = kProtocolVersion;
            dm->hdr.type = static_cast<uint8_t>(MsgType::kRelayDeliver);
            dm->addr = sender.virtual_ip;
            dm->src_port = rm->src_port;
            dm->inner_len = inner_len;
            std::memcpy(out + sizeof(RelayMsg), reinterpret_cast<uint8_t*>(rm) + sizeof(RelayMsg),
                        inner_len);
            const int out_len = static_cast<int>(sizeof(RelayMsg) + inner_len);

            if (rm->addr == 0) {
              // Broadcast. Discovery (port 1001) follows search_routing;
              // other ports (in-game data) walk the sender's room plus
              // explicit join-handshake reach pairs.
              const bool global = discovery;
              for (Peer* target : broadcast_targets) {
                Peer& pr = *target;
                send_to(out, out_len, pr.addr);
                ++pr.tx_pkts;
                pr.tx_bytes += inner_len;
                bytes_out += inner_len;
                if (!global)
                  flow_edges[(static_cast<uint64_t>(sender.virtual_ip) << 32) | pr.virtual_ip] = now;
              }
            } else {
              if (!dstp) {
                ++drops_unknown_dst;  // that vip is offline or not identified yet
                break;
              }
              Peer& dst = *dstp;
              send_to(out, out_len, dst.addr);
              ++dst.tx_pkts;
              dst.tx_bytes += inner_len;
              bytes_out += inner_len;
              if (search_routing == SearchRouting::kShadow) {
                const bool sender_host = host_peers.count(sender.virtual_ip) != 0;
                if (!sender_host && !answered && sender.room != dst.room &&
                    dst.last_search_ms > 0 &&
                    now - dst.last_search_ms <= kSearchReplyWindowMs)
                  g_non_host_unicasts_to_searcher.fetch_add(1, std::memory_order_relaxed);
                if (rm->src_port == kDiscoveryPort) {
                  Peer::ShadowSearchSlot* slot = find_recent_search(dst, now, nullptr);
                  if (slot) {
                    const int64_t delay = now - slot->sent_ms;
                    const int bucket = SearchReplyDelayBucket(delay);
                    if (bucket >= 0)
                      g_search_reply_delay[bucket].fetch_add(1, std::memory_order_relaxed);
                    if (sender_host) {
                      g_search_replies_from_hosts.fetch_add(1, std::memory_order_relaxed);
                      if (!slot->host_replied) {
                        slot->host_replied = true;
                        g_search_answered_by_host.fetch_add(1, std::memory_order_relaxed);
                      }
                    } else {
                      g_search_replies_from_non_hosts.fetch_add(1, std::memory_order_relaxed);
                      if (!slot->non_host_replied) {
                        slot->non_host_replied = true;
                        g_search_answered_by_non_host.fetch_add(1, std::memory_order_relaxed);
                      }
                    }
                  }
                }
              }
              if (rm->src_port == kDiscoveryPort) {
                // A unicast to the discovery port is a host answering a LAN
                // search: proof its session is live. It groups no one, but
                // lets the pair reach each other's broadcasts for a while.
                sender.lan_reply_ms = now;
                const int64_t until = now + LanReachMs();
                lan_reach[sender.virtual_ip][dst.virtual_ip] = until;
                lan_reach[dst.virtual_ip][sender.virtual_ip] = until;
              } else {
                // One player sending is not two playing together: the pair is
                // linked (one room) only once traffic flows both ways. Until
                // then the receiver's room broadcasts still reach the sender,
                // so the sender can follow the join, but not the other way.
                auto& previous = dir_seen[(uint64_t(sender.virtual_ip) << 32) | dst.virtual_ip];
                const auto key = LinkKey(sender.virtual_ip, dst.virtual_ip);
                if (answered) {
                  links[key].Answer(now, previous);
                  merge_rooms(sender.room, dst.room);
                } else {
                  links.erase(key);
                  bcast_reach[dst.virtual_ip][sender.virtual_ip] = now + LanReachMs();
                }
                previous = now;
                flow_edges[(static_cast<uint64_t>(sender.virtual_ip) << 32) | dst.virtual_ip] = now;
              }
            }
            break;
          }
          default:
            break;
        }
        } catch (const std::exception& e) {
          LogInfo("ERROR packet handling failed: %s\n", e.what());
        } catch (...) {
          LogInfo("ERROR packet handling failed: unknown exception\n");
        }
      }
    }

    int64_t now = NowMs();

    for (auto& kv : peers)
      if (kv.second.chat_out.size()) chat_tick(kv.second, now);

    // Drain admin commands from the dashboard (kick / ban / unban).
    {
      std::vector<AdminCmd> cmds;
      {
        std::lock_guard<std::mutex> lk(g_mtx);
        cmds.swap(g_cmds);
      }
      for (const auto& cm : cmds) {
        if (cm.type == 3) {
          cm.said->set_value(say(cm.text, cm.room, now));
          continue;
        }
        if (cm.type <= 2) {
          ApplyAdminCommand(cm, now, peers, banned_ips, kick_until, remove_peer);
          if (cm.type == 1 || cm.type == 2) bans_changed = true;
          continue;
        }
        if (cm.type == 6) {
          bans_changed |= std::erase_if(player_bans, [&](const PlayerBan& b) { return b.id == cm.id; }) != 0;
          std::erase_if(player_kicks, [&](const PlayerKick& k) { return k.id == cm.id; });
          continue;
        }
        const auto it = peers.find(cm.sid);
        if (it == peers.end()) continue;
        const Peer& p = it->second;
        const auto who = who_of(p.addr, p.info, p.sid, now);
        if (cm.type == 5) {
          PlayerBan ban;
          ban.id = ++next_notice_id;
          ban.has_key = who.has_key;
          std::copy(who.key.begin(), who.key.end(), ban.key.begin());
          ban.ip_net = who.ip;
          ban.ip_until = WallSec() + kBanAddressSec;
          ban.nick = Safe(p.info.gamertag).c_str();
          player_bans.push_back(std::move(ban));
          bans_changed = true;
        } else {
          player_kicks.push_back({++next_notice_id, who, now + int64_t(cm.minutes) * 60'000, Safe(p.info.gamertag).c_str()});
        }
        LogAdminAction(cm.type == 5, Ipv4NetToText(who.ip));
      }
      std::erase_if(player_kicks, [&](const PlayerKick& k) { return now >= k.until_ms; });
      bans_changed |= std::erase_if(player_bans, [](const PlayerBan& b) { return b.Over(); }) != 0;
      // Whoever is connected and was just sent away, or has just proved to be
      // somebody who was, goes now and not at the next heartbeat.
      if ((!cmds.empty() || now - last_sweep >= 1000) &&
          (!player_bans.empty() || !player_kicks.empty() || !cmds.empty())) {
        std::vector<uint64_t> gone;
        for (const auto& [sid, p] : peers)
          if (banned_ips.count(p.addr.sin_addr.s_addr) || shut_out(who_of(p.addr, p.info, sid, now), p.addr, now))
            gone.push_back(sid);
        for (const uint64_t sid : gone) remove_peer(sid, "sent away by admin");
      }
      if (bans_changed && now >= bans_save_ms) {
        // On Windows a program reading the file is enough to refuse the write.
        bans_changed = !SaveBansFile(BansPath(), banned_ips, player_bans);
        bans_save_ms = bans_changed ? now + 1000 : 0;
        if (bans_changed) LogInfo("ERROR cannot save relay bans file %s, trying again\n", BansPath().c_str());
      }
    }

    // Rooms follow the game traffic; refresh a few times a second.
    if (now - last_rooms >= RecomputeMs()) {
      last_rooms = now;
      recompute_rooms(now);
      vote_tick(now);
      market_tick(now);
      deliver_early(now);
    }

    // Periodic cumulative shadow summary at a bounded rate (aggregate counts
    // only, no addresses or gamertags), so a restart loses at most one period.
    if (search_routing == SearchRouting::kShadow && now - last_shadow_log >= ShadowLogMs()) {
      last_shadow_log = now;
      const auto L = [](const std::atomic<uint64_t>& v) {
        return static_cast<unsigned long long>(v.load(std::memory_order_relaxed));
      };
      LogInfo("search routing shadow: hosts=%zu uptime_s=%lld port1001_broadcasts=%llu "
              "with_host=%llu host_bcasts=%llu "
              "len0=%llu len1_15=%llu len16_63=%llu len64_255=%llu len256_plus=%llu "
              "answered_host=%llu answered_non_host=%llu host_replies=%llu "
              "non_host_replies=%llu non_host_unicasts=%llu delay_lt500=%llu delay_le2s=%llu "
              "delay_le10s=%llu\n",
              host_peers.size(), static_cast<long long>((now - start_ms) / 1000),
              L(g_port1001_broadcasts), L(g_port1001_broadcasts_with_host),
              L(g_port1001_broadcasts_by_hosts), L(g_port1001_len_buckets[0]),
              L(g_port1001_len_buckets[1]), L(g_port1001_len_buckets[2]),
              L(g_port1001_len_buckets[3]), L(g_port1001_len_buckets[4]),
              L(g_search_answered_by_host), L(g_search_answered_by_non_host),
              L(g_search_replies_from_hosts), L(g_search_replies_from_non_hosts),
              L(g_non_host_unicasts_to_searcher), L(g_search_reply_delay[0]),
              L(g_search_reply_delay[1]), L(g_search_reply_delay[2]));
    }

    // Move claims: ping the old address a few times, then decide. Any packet
    // from the old address after the claim (pong, heartbeat, relay) means
    // the game is still there, and the claimant is refused.
    for (auto it = moves.begin(); it != moves.end();) {
      auto pit = peers.find(it->first);
      if (pit == peers.end()) {
        it = moves.erase(it);
        continue;
      }
      Peer& p = pit->second;
      MoveProbe& mp = it->second;
      if (now - mp.start_ms < kMoveProbeMs) {
        if (mp.probes < 3 && now - mp.start_ms >= mp.probes * kMoveProbeEveryMs) {
          ++mp.probes;
          p.ping_sent_ms = now;
          send_ping(p.ping_token, p.addr);  // same token: a late pong still counts
        }
        ++it;
        continue;
      }
      const uint64_t nkey = KeyOf(mp.new_addr);
      if (p.last_seen_ms > mp.start_ms) {
        move_refused[nkey] = now + kMoveRefusedMs;
        if (now - last_move_refused_log >= 2000) {
          last_move_refused_log = now;
          LogInfo("REFUSED move of %s gt=\"%s\" to %s: the game still answers at %s\n",
                  VipStr(p.virtual_ip).c_str(), Safe(p.info.gamertag).c_str(),
                  AddrStr(mp.new_addr).c_str(), AddrStr(p.addr).c_str());
        }
      } else {
        auto taken = addr_to_sid.find(nkey);
        if (taken == addr_to_sid.end() || taken->second == it->first) {
          LogInfo("peer %s gt=\"%s\" moved %s -> %s (same game, same vip)\n",
                  VipStr(p.virtual_ip).c_str(), Safe(mp.info.gamertag).c_str(),
                  AddrStr(p.addr).c_str(), AddrStr(mp.new_addr).c_str());
          auto old = addr_to_sid.find(KeyOf(p.addr));
          if (old != addr_to_sid.end() && old->second == it->first) addr_to_sid.erase(old);
          {
            const uint32_t old_ip = p.addr.sin_addr.s_addr;
            const uint32_t new_ip = mp.new_addr.sin_addr.s_addr;
            if (old_ip != new_ip) {
              auto oc = peers_by_ip.find(old_ip);
              if (oc != peers_by_ip.end() && --oc->second <= 0) peers_by_ip.erase(oc);
              ++peers_by_ip[new_ip];
            }
          }
          p.addr = mp.new_addr;
          addr_to_sid[nkey] = it->first;
          p.last_seen_ms = now;
          const uint32_t claimed = mp.info.virtual_ip;
          store_session(p, mp.info, mp.new_addr, now);
          if (mp.is_register) {
            LogInfo("REGISTER vip=%s gt=\"%s\" \"%s\" port=%u host=%u %u/%u\n",
                    VipStr(p.virtual_ip).c_str(), Safe(p.info.gamertag).c_str(),
                    Safe(p.info.name).c_str(), p.info.host_port, p.info.is_host,
                    p.info.cur_players, p.info.max_players);
          }
          if (mp.is_register || claimed != p.virtual_ip) send_ack(p, p.addr);
        }
        // else another game took that address meanwhile: the claim is void.
      }
      it = moves.erase(it);
    }

    // RTT probes: fresh token to every peer every 2 s (peer echoes kPong).
    if (now - last_ping >= 2000) {
      last_ping = now;
      PingMsg pm{};
      pm.hdr.magic = kMagic;
      pm.hdr.version = kProtocolVersion;
      pm.hdr.type = static_cast<uint8_t>(MsgType::kPing);
      for (auto& kv : peers) {
        Peer& pr = kv.second;
        if (moves.count(kv.first)) continue;  // its move probe owns the token for now
        pr.ping_token = fresh_token();
        pr.ping_sent_ms = now;
        pm.token = pr.ping_token;
        sendto(sock, reinterpret_cast<const char*>(&pm), sizeof(pm), larecomp::online::SendFlags(),
               reinterpret_cast<const sockaddr*>(&pr.addr), sizeof(pr.addr));
      }
    }

    // relay_name.txt / relay_icon.png are picked up while running.
    if (now - last_identity_load >= g_identity_reload_ms.load()) {
      last_identity_load = now;
      LoadIdentity(false);
      read_limits();
      link_read();
    }

    // Publish a JSON snapshot for the dashboard every 500 ms.
    if (now - last_json >= 500) {
      last_json = now;
      const auto sizes = room_sizes();
      int hosts_n = 0, hosts_active = 0;
      for (const auto& kv : peers) {
        const char* hs = host_state(kv.second, now, sizes);
        if (hs[0]) ++hosts_n;
        if (std::strcmp(hs, "active") == 0) ++hosts_active;
      }
      // Observed links expire here, so they stay bounded when nobody asks.
      for (auto it = flow_edges.begin(); it != flow_edges.end();)
        it = (now - it->second > 5000) ? flow_edges.erase(it) : std::next(it);
      // The document is only built while the panel is being watched.
      if (now - g_state_demand_ms.load(std::memory_order_relaxed) <= kSnapshotDemandMs) {
        std::string j = "{\"uptime_ms\":" + std::to_string(now - start_ms);
        j += ",\"peers\":" + std::to_string(peers.size());
        j += ",\"hosts\":" + std::to_string(hosts_n);
        j += ",\"hosts_active\":" + std::to_string(hosts_active);
        j += ",\"rx\":" + std::to_string(rx_packets);
        j += ",\"relayed\":" + std::to_string(relayed);
        j += ",\"sendfail\":" + std::to_string(send_fails);
        j += ",\"drop_src\":" + std::to_string(drops_unknown_src);
        j += ",\"drop_dst\":" + std::to_string(drops_unknown_dst);
        j += ",\"next_vip\":\"" + VipStr(next_vip) + "\"";
        j += ",\"pending\":" + std::to_string(pending.size());
        j += ",\"drop_rate\":" + std::to_string(drops_rate);
        j += ",\"bytes_in\":" + std::to_string(bytes_in);
        j += ",\"bytes_out\":" + std::to_string(bytes_out);
        j += ",\"draining\":";
        j += g_drain_active.load() ? "true" : "false";
        {
          std::lock_guard<std::mutex> lk(g_ident_mtx);
          j += ",\"name\":\"" + JsonEscape(g_server_name.c_str()) + "\"";
          j += ",\"icon_bytes\":" + std::to_string(g_icon.size());
        }
        j += ",\"banned\":[";
        {
          bool f = true;
          for (auto ip : banned_ips) {
            char b[64];
            IpToStr(ip, b, sizeof(b));
            j += f ? "\"" : ",\"";
            j += b;
            j += "\"";
            f = false;
          }
        }
        j += "],\"sent_away\":[";
        {
          bool f = true;
          auto add = [&](uint32_t id, const std::string& nick, uint32_t ip, int64_t left_ms, int64_t address_ms) {
            j += f ? "{" : ",{";
            f = false;
            j += "\"id\":" + std::to_string(id) + ",\"nick\":\"" + JsonEscape(nick.c_str()) + "\",\"ip\":\"" +
                 Ipv4NetToText(ip) + "\",\"left_ms\":" + std::to_string(left_ms) + ",\"address_ms\":" +
                 std::to_string(address_ms) + "}";
          };
          for (const PlayerBan& b : player_bans) add(b.id, b.nick, b.ip_net, -1, b.AddressLeftMs());
          for (const PlayerKick& k : player_kicks) add(k.id, k.nick, k.who.ip, std::max<int64_t>(0, k.until_ms - now), 0);
        }
        j += "],\"list\":[";
        bool first = true;
        for (const auto& kv : peers) {
          const Peer& pr = kv.second;
          if (!first) j += ",";
          first = false;
          char ip[64];
          IpToStr(pr.addr.sin_addr.s_addr, ip, sizeof(ip));
          char xb[24], sb[24];
          std::snprintf(xb, sizeof(xb), "%016llX", static_cast<unsigned long long>(pr.info.xuid));
          std::snprintf(sb, sizeof(sb), "%016llX", static_cast<unsigned long long>(pr.sid));
          j += "{\"vip\":\"" + VipStr(pr.virtual_ip) + "\"";
          j += ",\"sid\":\"" + std::string(sb) + "\"";
          j += ",\"ip\":\"" + std::string(ip) + "\"";
          j += ",\"port\":" + std::to_string(ntohs(pr.addr.sin_port));
          j += ",\"gamertag\":\"" + JsonEscape(Safe(pr.info.gamertag).c_str()) + "\"";
          j += ",\"name\":\"" + JsonEscape(Safe(pr.info.name).c_str()) + "\"";
          j += ",\"xuid\":\"" + std::string(xb) + "\"";
          j += ",\"verified\":";
          j += who_of(pr.addr, pr.info, pr.sid, now).has_key ? "true" : "false";
          j += ",\"is_host\":" + std::string(pr.info.is_host ? "true" : "false");
          j += ",\"host_state\":\"" + std::string(host_state(pr, now, sizes)) + "\"";
          j += ",\"lan_reply_age_ms\":" +
               std::to_string(pr.lan_reply_ms ? now - pr.lan_reply_ms : -1);
          j += ",\"room\":\"" + VipStr(pr.room) + "\"";
          j += ",\"gamemode\":" + std::to_string(pr.info.gamemode);
          j += ",\"map\":" + std::to_string(pr.info.map);
          j += ",\"max\":" + std::to_string(pr.info.max_players);
          j += ",\"rtt\":" + std::to_string(pr.rtt_ms);
          j += ",\"conn_ms\":" + std::to_string(now - pr.connect_ms);
          j += ",\"rx_pkts\":" + std::to_string(pr.rx_pkts);
          j += ",\"tx_pkts\":" + std::to_string(pr.tx_pkts);
          j += ",\"rx_bytes\":" + std::to_string(pr.rx_bytes);
          j += ",\"tx_bytes\":" + std::to_string(pr.tx_bytes);
          j += ",\"peak_pps\":" + std::to_string(pr.peak_pkts[kClassAll]);
          j += ",\"peak_disc_pps\":" + std::to_string(pr.peak_pkts[kClassDiscovery]);
          j += ",\"peak_cold_pps\":" + std::to_string(pr.peak_pkts[kClassUnanswered]);
          j += "}";
        }
        j += "],\"edges\":[";
        {
          bool ef = true;
          for (auto it = flow_edges.begin(); it != flow_edges.end();) {
            if (now - it->second > 5000) {  // stale: peer stopped sending on that link
              it = flow_edges.erase(it);
              continue;
            }
            uint32_t s = static_cast<uint32_t>(it->first >> 32);
            uint32_t d = static_cast<uint32_t>(it->first & 0xFFFFFFFF);
            j += ef ? "{" : ",{";
            j += "\"f\":\"" + VipStr(s) + "\",\"t\":\"" + VipStr(d) + "\"}";
            ef = false;
            ++it;
          }
        }
        j += "]}";
        std::lock_guard<std::mutex> lk(g_mtx);
        g_json.swap(j);
        g_json_built_ms.store(now, std::memory_order_relaxed);
        g_json_cv.notify_all();
      }
      g_status_peers.store(static_cast<int>(peers.size()));
      g_status_hosts.store(hosts_n);
      g_status_active_rooms.store(hosts_active);

      // Log peer / host count changes (computed with the same rules as the dashboard).
      int current_peers = static_cast<int>(peers.size());
      if (current_peers != last_logged_peers || hosts_n != last_logged_hosts ||
          hosts_active != last_logged_active) {
        last_logged_peers = current_peers;
        last_logged_hosts = hosts_n;
        last_logged_active = hosts_active;
        LogInfo("peers=%d hosts=%d (active=%d) | rx=%llu relayed=%llu sendfail=%llu dropped=%llu\n",
                current_peers, hosts_n, hosts_active, static_cast<unsigned long long>(rx_packets),
                static_cast<unsigned long long>(relayed),
                static_cast<unsigned long long>(send_fails),
                static_cast<unsigned long long>(drops_unknown_src + drops_unknown_dst));
      }
    }

    if (now - last_sweep >= 1000) {
      last_sweep = now;
      std::vector<uint64_t> expired;
      for (const auto& kv : peers)
        if (now - kv.second.last_seen_ms > SessionTimeoutMs()) expired.push_back(kv.first);
      // A timed-out game keeps its vip: nothing else gets it (the counter only
      // moves forward), and it is adopted back if that game returns.
      for (uint64_t sid : expired) remove_peer(sid, "timed out");
      // Unproven addresses that never echoed their ping, and the address
      // guards once they lapse.
      for (auto it = pending.begin(); it != pending.end();) {
        if (now - it->second.first_ms > kPendingTtlMs)
          it = erase_pending(it);
        else
          ++it;
      }
      trim_order(pending_order);
      for (auto it = move_refused.begin(); it != move_refused.end();) {
        if (now >= it->second)
          it = move_refused.erase(it);
        else
          ++it;
      }
      for (auto it = replaced.begin(); it != replaced.end();) {
        if (now - it->second.when_ms >= kReplacedMemoryMs)
          it = replaced.erase(it);
        else
          ++it;
      }
      for (auto it = contested.begin(); it != contested.end();) {
        if (now >= it->second.second)
          it = contested.erase(it);
        else
          ++it;
      }
      for (auto it = admitted.begin(); it != admitted.end();) {
        // A draining relay gets no new proofs: a game sends each from a new
        // socket, which the public port now takes to the other relay. Its
        // players keep what they had when the drain began.
        if (drain_started && it->second >= now) it->second = now + larecomp::identity::kAdmitSec * 1000;
        if (it->second < now) {
          proven.erase(it->first);
          it = admitted.erase(it);
        } else {
          ++it;
        }
      }
      friends.Sweep(now);
      for (auto it = ip_budget.begin(); it != ip_budget.end();) {
        if (now - it->second.last_ms > 10000)
          it = ip_budget.erase(it);
        else
          ++it;
      }
      for (auto it = grace_start.begin(); it != grace_start.end();) {
        if (now - it->second > kGraceMemoryMs)
          it = grace_start.erase(it);
        else
          ++it;
      }
      // A peer whose grace ran out without a proof leaves now, not at its
      // next heartbeat.
      bool enforce_now;
      int grace_now;
      {
        std::lock_guard<std::mutex> lk(g_ident_mtx);
        enforce_now = g_ident.id_enforce;
        grace_now = g_ident.id_grace_sec;
      }
      if (enforce_now) {
        namespace ident = larecomp::identity;
        std::vector<uint64_t> unproved;
        for (const auto& kv : peers) {
          const std::pair<uint32_t, std::string> who{
              kv.second.addr.sin_addr.s_addr,
              ident::NormalizeNick(ident::NickFromField(kv.second.info.gamertag, sizeof(kv.second.info.gamertag)))};
          auto ad = admitted.find(who);
          if (ad != admitted.end() && ad->second >= now) continue;
          auto g = grace_start.find(kv.first);
          if (g != grace_start.end() && now - g->second < int64_t(grace_now) * 1000) continue;
          unproved.push_back(kv.first);
        }
        for (uint64_t sid : unproved) remove_peer(sid, "nick not proved in time");
      }
    }
    if (g_stop_requested) break;
    if (drain_started) {
      if (peers.empty()) {
        LogInfo("drain: no peers left, stopping\n");
        break;
      }
      if (NowMs() >= drain_deadline) {
        LogInfo("drain: time limit reached with %zu peer(s), stopping\n", peers.size());
        break;
      }
    }
  }

  LogInfo("relay stopping (saving state)\n");
  state_writer.Stop();
  if (!SaveState(next_vip)) LogInfo("cannot save relay state on exit %s\n", g_state_path.c_str());
  g_shutting_down.store(true);
  {
    std::lock_guard<std::mutex> lk(g_mods_wake_mtx);
    g_mods_dirty = true;
  }
  g_mods_wake.notify_all();
  {
    std::lock_guard<std::mutex> lk(g_drain_wake_mtx);
  }
  g_drain_wake.notify_all();
  const auto shutdown_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  auto helpers_done = [&] {
    return (!mods_thread.joinable() || g_mods_stopped.load()) &&
           (!announce_thread.joinable() || g_announce_stopped.load()) &&
           (!http_thread.joinable() || g_http_stopped.load()) && g_downloads.load() == 0;
  };
  while (!helpers_done() && std::chrono::steady_clock::now() < shutdown_deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  if (helpers_done()) {
    if (mods_thread.joinable()) mods_thread.join();
    if (announce_thread.joinable()) announce_thread.join();
    if (http_thread.joinable()) http_thread.join();
    LARECOMP_CLOSESOCK(sock);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
  }
  LogInfo("ERROR helpers did not stop within the shutdown deadline\n");
#ifdef LARECOMP_RELAY_TESTING
  if (mods_thread.joinable()) mods_thread.detach();
  if (announce_thread.joinable()) announce_thread.detach();
  if (http_thread.joinable()) http_thread.detach();
  LARECOMP_CLOSESOCK(sock);
  return 3;
#else
  larecomp::online::FlushLog(std::chrono::seconds(1));
  std::fflush(nullptr);
  std::_Exit(0);
#endif
}

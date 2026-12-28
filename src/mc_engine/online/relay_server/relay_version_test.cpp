// Raw-wire checks for the relay's online version range, range query and
// reserved SessionInfo property stripping. No game, no SDK.
// The host list checks move the relay's clock.
#ifndef LARECOMP_RELAY_TESTING
#define LARECOMP_RELAY_TESTING
#endif
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_log_capture.h"

#include <functional>
#include <memory>
#include <set>
#include <vector>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
namespace br = larecomp::browser;

// Raw wire constants (kept independent of the new header names so this test
// also compiles and fails against the old relay).
constexpr uint32_t kWireMagic = 0x3230434Du;
constexpr uint32_t kWireVersion = 5;
constexpr uint8_t kRangeQuery = 33;
constexpr uint8_t kRangeAnswer = 34;
constexpr uint32_t kVersionPropId = 0x1C415256u;
constexpr uint32_t kMarkerPropId = 0x1C41524Du;
constexpr uint16_t kGamePropsCap = 38;
static bool IsReservedId(uint32_t id) { return id == kVersionPropId || id == kMarkerPropId; }
#pragma pack(push, 1)
struct WireHeader {
  uint32_t magic;
  uint32_t version;
  uint8_t type;
};
struct RangeMsg {
  WireHeader hdr;
  uint32_t token;
  uint32_t min_version;
  uint32_t max_version;
};
#pragma pack(pop)
static_assert(sizeof(RangeMsg) == sizeof(WireHeader) + 12, "range messages are one size");

static int g_failures = 0;
static void Check(bool ok, const char* what) {
  if (!ok) {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what);
  }
}

static uint16_t PickRelayPort() {
  for (int i = 0; i < 200; ++i) {
    socket_t u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (u == INVALID_SOCKET) return 0;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001);
    if (bind(u, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) { LARECOMP_CLOSESOCK(u); continue; }
    socklen_t n = sizeof(a);
    if (getsockname(u, reinterpret_cast<sockaddr*>(&a), &n) != 0) { LARECOMP_CLOSESOCK(u); continue; }
    const uint16_t p = ntohs(a.sin_port);
    LARECOMP_CLOSESOCK(u);
    if (p == 0 || p >= 65535) continue;
    socket_t t = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (t == INVALID_SOCKET) continue;
    a.sin_port = htons(static_cast<uint16_t>(p + 1));
    if (bind(t, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) {
      LARECOMP_CLOSESOCK(t);
      return p;
    }
    LARECOMP_CLOSESOCK(t);
  }
  return 0;
}

static void WriteFile(const fs::path& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

static int WaitRecv(socket_t s, void* buf, int cap, int timeout_ms) {
  fd_set rd;
  FD_ZERO(&rd);
  FD_SET(s, &rd);
  timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  if (select(int(s) + 1, &rd, nullptr, nullptr, &tv) <= 0) return -1;
  return int(recv(s, static_cast<char*>(buf), cap, 0));
}

struct Raw {
  socket_t s = INVALID_SOCKET;
  sockaddr_in relay{};
  explicit Raw(uint16_t port) {
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    relay.sin_family = AF_INET;
    relay.sin_addr.s_addr = htonl(0x7f000001);
    relay.sin_port = htons(port);
    if (s != INVALID_SOCKET) connect(s, reinterpret_cast<sockaddr*>(&relay), sizeof(relay));
  }
  ~Raw() { if (s != INVALID_SOCKET) LARECOMP_CLOSESOCK(s); }
  bool Send(const void* data, size_t n) {
    return s != INVALID_SOCKET && send(s, static_cast<const char*>(data), int(n), 0) == int(n);
  }
};

struct RangeAnswer {
  bool answered = false;
  uint32_t min = 0, max = 0;
  int bytes = 0;
};

static RangeAnswer AskRange(uint16_t port, uint32_t token, int timeout_ms = 300) {
  RangeAnswer out;
  Raw c(port);
  RangeMsg q{};
  q.hdr.magic = kWireMagic;
  q.hdr.version = kWireVersion;
  q.hdr.type = kRangeQuery;
  q.token = token;
  if (!c.Send(&q, sizeof(q))) return out;
  uint8_t buf[128] = {};
  const int n = WaitRecv(c.s, buf, sizeof(buf), timeout_ms);
  if (n != int(sizeof(RangeMsg))) return out;
  RangeMsg a{};
  std::memcpy(&a, buf, sizeof(a));
  if (a.hdr.magic != kWireMagic || a.hdr.version != kWireVersion || a.hdr.type != kRangeAnswer ||
      a.token != token)
    return out;
  out.answered = true;
  out.min = a.min_version;
  out.max = a.max_version;
  out.bytes = n;
  return out;
}

static bool WaitRange(uint16_t port, uint32_t want_min, uint32_t want_max, int timeout_ms = 4000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  uint32_t token = 0x600D0000u;
  while (std::chrono::steady_clock::now() < end) {
    const RangeAnswer a = AskRange(port, token++, 150);
    if (a.answered && a.min == want_min && a.max == want_max) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
  }
  return false;
}

static long long StatusInt(const char* field) {
  const std::string j = BuildStatusJson();
  const std::string key = std::string("\"") + field + "\":";
  const size_t at = j.find(key);
  if (at == std::string::npos) return -1;
  return std::strtoll(j.c_str() + at + key.size(), nullptr, 10);
}

static bool WaitLogContains(const fs::path& path, const char* needle, int timeout_ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    std::ifstream in(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.find(needle) != std::string::npos) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

static SessionInfo BaseSession(uint64_t sid, bool host) {
  SessionInfo s{};
  s.session_id = sid;
  s.host_port = 40000;
  s.gamemode = 1;
  s.map = 1;
  s.max_players = 8;
  s.cur_players = 1;
  s.is_host = host ? 1 : 0;
  std::snprintf(s.name, sizeof(s.name), "Room %llu", static_cast<unsigned long long>(sid));
  std::snprintf(s.gamertag, sizeof(s.gamertag), "P%llu", static_cast<unsigned long long>(sid & 0xFFFFFF));
  s.xuid = sid;
  return s;
}

static void SetProps(SessionInfo& s, int game_props, bool with_version, uint32_t version, bool with_marker) {
  s.prop_count = 0;
  for (int i = 0; i < game_props; ++i) s.props[s.prop_count++] = {0x1000u + uint32_t(i), 0x2000u + uint32_t(i)};
  if (with_version) s.props[s.prop_count++] = {kVersionPropId, version};
  if (with_marker) s.props[s.prop_count++] = {kMarkerPropId, 1};
}

static bool PropsAreOnly(const SessionInfo& s, int game_props, const char* what) {
  bool ok = s.prop_count == uint16_t(game_props);
  for (int i = 0; i < game_props && ok; ++i) {
    ok = s.props[i].id == 0x1000u + uint32_t(i) && s.props[i].value == 0x2000u + uint32_t(i) &&
         !IsReservedId(s.props[i].id);
  }
  if (!ok) std::fprintf(stderr, "  %s: prop_count=%u\n", what, unsigned(s.prop_count));
  return ok;
}

// The relay copies the whole SessionInfo, so every one of the 40 slots must be
// clean: no reserved id anywhere, and zeros after prop_count.
static bool AllSlotsClean(const SessionInfo& s, int game_props, const char* what) {
  bool ok = PropsAreOnly(s, game_props, what);
  for (int i = 0; i < int(kMaxSessionProps); ++i) {
    if (IsReservedId(s.props[i].id)) ok = false;
    if (i >= game_props && (s.props[i].id != 0 || s.props[i].value != 0)) ok = false;
  }
  if (!ok) std::fprintf(stderr, "  %s: reserved id or nonzero tail outside prop_count\n", what);
  return ok;
}

static bool SendRegister(Raw& c, const SessionInfo& s, uint8_t type = static_cast<uint8_t>(MsgType::kRegister)) {
  RegisterMsg m{};
  m.hdr.magic = kMagic;
  m.hdr.version = kProtocolVersion;
  m.hdr.type = type;
  m.session = s;
  return c.Send(&m, sizeof(m));
}

// An answer over UDP can be lost on a busy machine, so a test that waits for one asks again now and then, as a
// game does. A test that expects silence sends once and listens.
constexpr auto kAskAgain = std::chrono::milliseconds(500);

// The answer `take` accepts to a question that `ask` sends, asked again until it comes.
template <class Ask, class Take>
static bool Answered(Raw& c, const Ask& ask, const Take& take, int timeout_ms = 3000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  auto again = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() < end) {
    if (std::chrono::steady_clock::now() >= again) {
      again = std::chrono::steady_clock::now() + kAskAgain;
      if (!ask()) return false;
    }
    uint8_t buf[2048] = {};
    const int n = WaitRecv(c.s, buf, sizeof(buf), 50);
    if (n > 0 && take(buf, n)) return true;
  }
  return false;
}

// `ask` sends the register once more; without it this only waits.
static bool WaitAck(Raw& c, SessionInfo* ack, const std::function<bool()>& ask = {}, int timeout_ms = 3000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  auto again = std::chrono::steady_clock::now() + kAskAgain;
  while (std::chrono::steady_clock::now() < end) {
    if (ask && std::chrono::steady_clock::now() >= again) {
      again = std::chrono::steady_clock::now() + kAskAgain;
      ask();
    }
    uint8_t buf[1024] = {};
    const int n = WaitRecv(c.s, buf, sizeof(buf), 50);
    if (n < int(sizeof(MsgHeader))) continue;
    MsgHeader h{};
    std::memcpy(&h, buf, sizeof(h));
    if (h.magic != kMagic || h.version != kProtocolVersion) continue;
    if (h.type == static_cast<uint8_t>(MsgType::kPing) && n >= int(sizeof(PingMsg))) {
      PingMsg p{};
      std::memcpy(&p, buf, sizeof(p));
      p.hdr.type = static_cast<uint8_t>(MsgType::kPong);
      c.Send(&p, sizeof(p));
      continue;
    }
    if (h.type == static_cast<uint8_t>(MsgType::kRegisterAck) && n == int(sizeof(RegisterMsg))) {
      RegisterMsg r{};
      std::memcpy(&r, buf, sizeof(r));
      if (ack) *ack = r.session;
      return true;
    }
  }
  return false;
}

static bool ExpectSilence(Raw& c, int timeout_ms = 250) {
  uint8_t buf[1024];
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
    if (WaitRecv(c.s, buf, sizeof(buf), int(left.count())) > 0) return false;
  }
  return true;
}

static bool RegisterNew(Raw& c, uint64_t sid, int game_props, bool with_version, uint32_t version,
                        bool with_marker, SessionInfo* ack) {
  SessionInfo s = BaseSession(sid, true);
  SetProps(s, game_props, with_version, version, with_marker);
  if (!SendRegister(c, s)) return false;
  return WaitAck(c, ack, [&] { return SendRegister(c, s); });
}

static bool QueryList(Raw& c, uint64_t want_sid, SessionInfo* out) {
  MsgHeader q{};
  q.magic = kMagic;
  q.version = kProtocolVersion;
  q.type = static_cast<uint8_t>(MsgType::kQuery);
  uint8_t buf[2048] = {};
  int n = 0;
  if (!Answered(c, [&] { return c.Send(&q, sizeof(q)); },
                [&](const uint8_t* got, int len) {
                  MsgHeader h{};
                  if (len < int(sizeof(ListMsg))) return false;
                  std::memcpy(&h, got, sizeof(h));
                  if (h.type != static_cast<uint8_t>(MsgType::kList)) return false;
                  std::memcpy(buf, got, size_t(len));
                  n = len;
                  return true;
                }))
    return false;
  ListMsg lm{};
  std::memcpy(&lm, buf, sizeof(lm));
  if (lm.hdr.magic != kMagic || lm.hdr.version != kProtocolVersion ||
      lm.hdr.type != static_cast<uint8_t>(MsgType::kList))
    return false;
  const int count = lm.count;
  if (n < int(sizeof(ListMsg) + size_t(count) * sizeof(SessionInfo))) return false;
  for (int i = 0; i < count; ++i) {
    SessionInfo si{};
    std::memcpy(&si, buf + sizeof(ListMsg) + size_t(i) * sizeof(SessionInfo), sizeof(si));
    if (si.session_id == want_sid) {
      if (out) *out = si;
      return true;
    }
  }
  return false;
}

struct RoomsOld {
  br::Header hdr;
  uint32_t token;
  uint16_t page;
  uint16_t total;
  uint8_t count;
  br::Room rooms[br::kRoomsPerPage];
};

static bool QueryRooms(Raw& c, uint32_t token, br::RoomsMsg* out) {
  br::RoomsMsg q{};
  q.hdr.magic = kMagic;
  q.hdr.version = kProtocolVersion;
  q.hdr.type = br::kRoomsQuery;
  q.token = token;
  q.page = 0;
  br::RoomsMsg a{};
  const bool answered = Answered(c, [&] { return c.Send(&q, sizeof(q)); }, [&](const uint8_t* got, int n) {
    if (n != int(sizeof(br::RoomsMsg))) return false;
    std::memcpy(&a, got, sizeof(a));
    return a.hdr.magic == kMagic && a.hdr.version == kProtocolVersion && a.hdr.type == br::kRooms && a.token == token;
  });
  if (answered && out) *out = a;
  return answered;
}

// The pre-existing 73-byte relay info message (relay_info.cpp), read by its old layout.
#pragma pack(push, 1)
struct OldInfoMsg {
  uint32_t magic;
  uint32_t version;
  uint8_t type;
  uint32_t token;
  uint16_t players;
  uint16_t sessions;
  uint32_t icon_size;
  uint32_t icon_crc;
  char name[48];
};
#pragma pack(pop)
static_assert(sizeof(OldInfoMsg) == 73, "old info readers expect 73 bytes");

// The host list: how many rooms, which, in what order, and that each gets a turn.

// PickRooms alone: the order, and no room left out for good, whatever the number
// of rooms and however many lists the player asks between two looks.
static void RoomPickChecks() {
  using Tiers = std::array<std::vector<int>, kRoomTiers>;
  Check(PickRooms(Tiers{{{2}, {1}, {3}}}, 3, 0) == std::vector<int>({2, 1, 3}),
        "active, alone, full in that order");
  Check(PickRooms(Tiers{{{}, {}, {3}}}, 3, 0) == std::vector<int>({3}), "a full room alone is still listed");
  bool order = true, turns = true;
  for (int active = 0; active <= 8; ++active) {
    for (int alone = 0; alone <= 8; ++alone) {
      for (size_t places = 2; places <= 3; ++places) {
        Tiers t;
        for (int i = 0; i < active; ++i) t[kRoomActive].push_back(i);
        for (int i = 0; i < alone; ++i) t[kRoomAlone].push_back(100 + i);
        t[kRoomFull] = {200, 201};
        for (uint32_t turn = 0; turn < 60; ++turn) {
          const std::vector<int> got = PickRooms(t, places, turn);
          order = order && got.size() == (std::min)(places, size_t(active + alone + 2));
          for (size_t i = 0; i < got.size(); ++i)
            for (size_t k = i + 1; k < got.size(); ++k)
              order = order && got[i] != got[k] && got[i] / 100 <= got[k] / 100;
        }
      }
    }
  }
  Check(order, "every list is as long as it can be, without repeats, best rooms first");
  for (int n = 1; n <= 40; ++n) {
    for (size_t places = 2; places <= 3; ++places) {
      for (uint32_t every = 1; every <= 6; ++every) {
        for (int tier = 0; tier < kRoomTiers; ++tier) {
          Tiers t;
          for (int i = 0; i < n; ++i) t[tier].push_back(i);
          if (tier == kRoomActive) t[kRoomAlone] = {100, 101};
          std::set<int> seen;
          for (uint32_t turn = 0; turn < 3000; turn += every)
            for (int room : PickRooms(t, places, turn)) seen.insert(room);
          const bool all = int(seen.size()) == n + (tier == kRoomActive ? 2 : 0);
          if (!all)
            std::fprintf(stderr, "  n=%d places=%zu every=%u tier=%d seen=%zu\n", n, places, every, tier, seen.size());
          turns = turns && all;
        }
      }
    }
  }
  Check(turns, "every room gets its turn");
}

struct RoomList {
  std::vector<uint32_t> vips;
  int bytes = 0;
};

struct Member {
  std::unique_ptr<Raw> c;
  uint32_t vip = 0;
};

static RoomList AskList(Member& player) {
  Raw& c = *player.c;
  // The relay answers ten lists a second to one player.
  g_test_now_offset_ms.fetch_add(1000);
  uint8_t buf[2048];
  while (WaitRecv(c.s, buf, sizeof(buf), 0) > 0) {
  }
  MsgHeader q{};
  q.magic = kMagic;
  q.version = kProtocolVersion;
  q.type = static_cast<uint8_t>(MsgType::kQuery);
  RoomList out;
  Check(Answered(c, [&] { return c.Send(&q, sizeof(q)); },
                 [&](const uint8_t* got, int len) {
                   MsgHeader h{};
                   if (len < int(sizeof(ListMsg))) return false;
                   std::memcpy(&h, got, sizeof(h));
                   if (h.type != static_cast<uint8_t>(MsgType::kList)) return false;
                   ListMsg lm{};
                   std::memcpy(&lm, got, sizeof(lm));
                   if (len != int(sizeof(ListMsg) + lm.count * sizeof(SessionInfo))) return false;
                   out.bytes = len;
                   for (int i = 0; i < int(lm.count); ++i) {
                     SessionInfo si{};
                     std::memcpy(&si, got + sizeof(ListMsg) + size_t(i) * sizeof(SessionInfo), sizeof(si));
                     out.vips.push_back(si.virtual_ip);
                   }
                   return true;
                 }),
        "host list answered");
  return out;
}

static Member Join(uint16_t port, uint64_t sid, bool host, uint8_t max_players) {
  Member m;
  m.c = std::make_unique<Raw>(port);
  SessionInfo s = BaseSession(sid, host);
  s.max_players = max_players;
  SetProps(s, 0, true, 2, false);
  SessionInfo ack{};
  Check(SendRegister(*m.c, s) && WaitAck(*m.c, &ack, [&] { return SendRegister(*m.c, s); }), "room list peer registered");
  m.vip = ack.virtual_ip;
  return m;
}

// Game packets both ways put two players in one room.
static void EnterRoom(const Member& guest, const Member& host) {
  auto send = [](const Member& from, const Member& to) {
    uint8_t out[sizeof(RelayMsg) + 4] = {};
    RelayMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    m.addr = to.vip;
    m.src_port = 1000;
    m.inner_len = 4;
    std::memcpy(out, &m, sizeof(m));
    from.c->Send(out, sizeof(out));
  };
  send(guest, host);
  send(host, guest);
}

static void Pick(Member& player, uint32_t host_vip) {
  br::TargetHintMsg m{};
  m.hdr.magic = kMagic;
  m.hdr.version = kProtocolVersion;
  m.hdr.type = br::kTargetHint;
  m.host_vip = host_vip;
  Check(Answered(*player.c, [&] { return player.c->Send(&m, sizeof(m)); },
                 [&](const uint8_t* got, int len) {
                   return len == int(sizeof(m)) && got[8] == br::kTargetHint;
                 }),
        "picked room acknowledged");
}

static void RoomListChecks(uint16_t port) {
  // Lets the peers of the checks above time out, then keeps time from expiring anyone here.
  g_test_now_offset_ms.fetch_add(60000);
  for (int i = 0; i < 300 && StatusInt("peers") != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  Check(StatusInt("peers") == 0, "earlier peers expired");
  g_test_session_timeout_ms.store(1000000000);
  g_test_link_ttl_ms.store(1000000000);
  g_test_together_ms.store(0);  // a room counts its guests at once here

  Member player = Join(port, 0x7000, false, 8);
  Member other = Join(port, 0x7001, false, 8);
  std::vector<Member> rooms;
  const size_t kFull = 9;  // the room with two places
  for (size_t n : {1, 2, 3, 4, 40}) {
    while (rooms.size() < n)
      rooms.push_back(Join(port, 0x7100 + rooms.size(), true, rooms.size() == kFull ? 2 : 8));
    std::set<uint32_t> seen, first;
    std::vector<uint32_t> before;
    bool sizes = true, fresh = true;
    for (size_t i = 0; i < 3 * n; ++i) {
      const RoomList got = AskList(player);
      sizes = sizes && got.vips.size() == (std::min)(n, size_t(3)) &&
              got.bytes == int(11 + got.vips.size() * 407) && got.bytes <= 1232;
      if (got.vips.empty()) break;
      seen.insert(got.vips.begin(), got.vips.end());
      first.insert(got.vips[0]);
      // Two lists in a row share no room, except perhaps where a round ends.
      if (n >= 40 && i < 20) {
        for (uint32_t vip : got.vips) fresh = fresh && std::count(before.begin(), before.end(), vip) == 0;
        AskList(other);  // another player's search does not change this one's turn
      }
      before = got.vips;
    }
    if (!sizes || !fresh || seen.size() != n || first.size() != n) std::fprintf(stderr, "  with %zu rooms\n", n);
    Check(sizes, "three rooms at most, never over 1232 bytes");
    Check(fresh, "searching again shows other rooms");
    Check(seen.size() == n, "every room is listed in turn");
    Check(first.size() == n, "every room is first in turn");
  }

  std::vector<Member> guests;
  auto fill = [&](size_t room) {
    guests.push_back(Join(port, 0x7800 + guests.size(), false, 8));
    EnterRoom(guests.back(), rooms[room]);
  };
  auto is = [&](uint32_t vip, std::initializer_list<size_t> of) {
    for (size_t i : of)
      if (rooms[i].vip == vip) return true;
    return false;
  };
  fill(30);
  fill(17);
  fill(kFull);
  bool order = true;
  std::set<uint32_t> third;
  for (int i = 0; i < 80; ++i) {
    const RoomList got = AskList(player);
    order = order && got.vips.size() == 3 && is(got.vips[0], {17, 30}) && is(got.vips[1], {17, 30}) &&
            !is(got.vips[2], {17, 30, kFull});
    if (got.vips.size() == 3) third.insert(got.vips[2]);
  }
  Check(order, "rooms with company come first, full rooms are not in the way");
  Check(third.size() == 37, "rooms with one player take turns for the place left");

  Pick(player, rooms[kFull].vip);
  RoomList got = AskList(player);
  Check(got.vips.size() == 3 && got.vips[0] == rooms[kFull].vip && is(got.vips[1], {17, 30}) &&
            is(got.vips[2], {17, 30}) && got.bytes == 1232,
        "a picked room is first, then the usual order");
  Pick(player, rooms[30].vip);
  got = AskList(player);
  Check(got.vips.size() == 3 && got.vips[0] == rooms[30].vip && got.vips[1] == rooms[17].vip &&
            !is(got.vips[2], {17, 30, kFull}),
        "a picked room is listed once");
  Pick(player, 0);

  fill(2);
  fill(21);
  std::set<uint32_t> active, alone;
  bool mixed = true;
  for (int i = 0; i < 150; ++i) {
    got = AskList(player);
    if (got.vips.size() != 3) {
      mixed = false;
      break;
    }
    mixed = mixed && is(got.vips[0], {2, 17, 21, 30}) && is(got.vips[1], {2, 17, 21, 30}) &&
            !is(got.vips[2], {kFull});
    for (uint32_t vip : got.vips) (is(vip, {2, 17, 21, 30}) ? active : alone).insert(vip);
  }
  Check(mixed, "with enough active rooms they keep the first two places");
  Check(active.size() == 4, "active rooms take turns");
  Check(alone.size() == 35, "a room with one player is still listed now and then");
}

// The list counts those who stayed: a game whose join the host turns down trades data with it for a moment only.
static void CountChecks(uint16_t port) {
  g_test_now_offset_ms.fetch_add(60000);
  g_test_link_ttl_ms.store(5000);
  g_test_session_timeout_ms.store(60000);
  for (int i = 0; i < 1000 && StatusInt("peers") != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  g_test_link_ttl_ms.store(1000000000);
  g_test_session_timeout_ms.store(1000000000);
  g_test_together_ms.store(500);
  Member host = Join(port, 0x9000, true, 8), guest = Join(port, 0x9001, false, 8), looker = Join(port, 0x9002, false, 8);
  auto count = [&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(350));  // rooms are worked out a few times a second
    g_test_now_offset_ms.fetch_add(1000);                         // and a player gets only a few lists a second
    SessionInfo listed{};
    return QueryList(*looker.c, 0x9000, &listed) ? int(listed.cur_players) : -1;
  };
  g_test_together_ms.store(1000000);
  EnterRoom(guest, host);
  Check(count() == 1, "a player who just arrived is not counted");
  g_test_together_ms.store(500);
  EnterRoom(guest, host);  // the test clock has moved past the time needed
  Check(count() == 2, "a player both sides kept trading with is counted");
  g_test_together_ms.store(0);
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  static_assert(sizeof(br::DetailsMsg) == 469, "old details readers expect 469 bytes");

  const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const fs::path root = fs::temp_directory_path() / ("larecomp_relay_version_" + unique);
  const fs::path data_dir = root / "data";
  fs::create_directories(data_dir);
  const std::string base_cfg = "name = \"Version Test Relay\"\nidentity_master_key = \"\"\n";
  WriteFile(data_dir / "server.toml", "online_version_max = 1\n");
  const fs::path log_path = root / "relay.log";
  TestLogCapture capture(log_path);
  Check(capture.good(), "capture relay log");
  const uint16_t port = PickRelayPort();
  Check(port != 0, "found a free loopback port pair");
  if (!port || !capture.good()) return 1;
  g_identity_reload_ms.store(100);
  std::vector<std::string> arg_text = {"larecomp_relay_server", "--bind", "127.0.0.1", "--port",
                                       std::to_string(port), "--data-dir", data_dir.string()};
  std::vector<char*> args;
  for (auto& s : arg_text) args.push_back(s.data());
  std::atomic<int> relay_rc{-1};
  std::thread relay([&] { relay_rc = larecomp_relay_program_main(int(args.size()), args.data()); });

  Check(WaitRange(port, 1, 1, 6000), "maximum alone starts a version 1 relay");
  if (relay_rc.load() != -1) {
    relay.join();
    capture.Finish();
    fs::remove_all(root);
    return 1;
  }
  WriteFile(data_dir / "server.toml", base_cfg + "online_version_min = 2\nonline_version_max = 3\n");
  const bool up = WaitRange(port, 2, 3, 6000);
  Check(up, "range query is answered: red");
  const RangeAnswer initial = AskRange(port, 0x12345678u);
  Check(initial.answered && initial.min == 2 && initial.max == 3 && initial.bytes == int(sizeof(RangeMsg)),
        "range query answered with token, effective range and same-size answer: red");

  // Two fresh senders outside the range: each must see no ping and no ack,
  // create no peer, and count in /status.
  {
    Raw cold(port);
    SessionInfo cs = BaseSession(0x1001, true);
    SetProps(cs, 2, true, 1, true);
    Check(SendRegister(cold, cs) && ExpectSilence(cold), "too old register gets no ping or ack: red");
    Check(StatusInt("version_refused") == 1, "too old refusal counted in status: red");
    Raw cnew(port);
    SessionInfo ns = BaseSession(0x1002, true);
    SetProps(ns, 2, true, 4, true);
    Check(SendRegister(cnew, ns) && ExpectSilence(cnew), "too new register gets no ping or ack: red");
    Check(StatusInt("version_refused") == 2, "too new refusal counted in status: red");
    // More quick refusals: the log stays bounded, the counter does not.
    for (int i = 0; i < 5; ++i) {
      SessionInfo rs = BaseSession(0x1010 + uint64_t(i), true);
      SetProps(rs, 0, true, 1, false);
      SendRegister(cold, rs);
    }
    for (int i = 0; i < 100 && StatusInt("version_refused") < 7; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Check(StatusInt("version_refused") == 7, "every refusal counted, log stays bounded: red");
    Check(StatusInt("peers") == 0, "refused registers create no peer: red");
  }

  // In-range host with game props plus both reserved props: ack and all public
  // exits strip the reserved properties; in-range is a guard on the base.
  Raw host(port);
  SessionInfo host_ack{};
  Check(RegisterNew(host, 0x2001, 2, true, 2, true, &host_ack), "guard: in-range register accepted");
  Check(AllSlotsClean(host_ack, 2, "ack"), "register ack strips reserved properties from all 40 slots: red");

  Raw requester(port);
  SessionInfo req_ack{};
  Check(RegisterNew(requester, 0x3001, 0, true, 2, false, &req_ack), "guard: in-range requester accepted");
  {
    SessionInfo listed{};
    Check(QueryList(requester, 0x2001, &listed) && AllSlotsClean(listed, 2, "list"),
          "host list strips reserved properties from all 40 slots: red");
    br::RoomsMsg rooms{};
    Check(QueryRooms(requester, 0x4444u, &rooms), "guard: rooms query answered");
    bool found = false;
    for (int i = 0; i < int(rooms.count); ++i) {
      const br::Room& r = rooms.rooms[i];
      if (r.host_vip != host_ack.virtual_ip) continue;
      found = true;
      bool ok = r.prop_count == 2;
      for (int k = 0; k < 2 && ok; ++k) {
        ok = r.props[k].id == 0x1000u + uint32_t(k) && r.props[k].value == 0x2000u + uint32_t(k) &&
             !IsReservedId(r.props[k].id);
      }
      Check(ok, "rooms reply strips reserved properties: red");
    }
    Check(found, "guard: host room listed");
  }
  // Full 40-property register: 38 game props + both reserved properties.
  Raw full(port);
  SessionInfo full_ack{};
  Check(RegisterNew(full, 0x2002, kGamePropsCap, true, 2, true, &full_ack),
        "guard: 40-slot register accepted");
  Check(AllSlotsClean(full_ack, kGamePropsCap, "full ack"),
        "a full 40-property set leaves the 38 game props: red");

  // Invalid range reload keeps last good (2..3).
  WriteFile(data_dir / "server.toml", base_cfg + "online_version_min = 9\nonline_version_max = 2\n");
  Check(WaitLogContains(log_path, "keeping last good settings", 3000),
        "invalid reload is logged before the range check: red");
  {
    const RangeAnswer a = AskRange(port, 0x5555u);
    Check(a.answered && a.min == 2 && a.max == 3, "invalid range keeps last good range: red");
  }

  // Valid reload to 4..5: existing peers stay, new registers checked.
  WriteFile(data_dir / "server.toml", base_cfg + "online_version_min = 4\nonline_version_max = 5\n");
  Check(WaitRange(port, 4, 5), "valid reload publishes new range: red");
  {
    const long long refused_before = StatusInt("version_refused");
    SessionInfo hb = host_ack;
    SetProps(hb, 2, true, 2, true);
    hb.virtual_ip = host_ack.virtual_ip;
    Check(SendRegister(host, hb, static_cast<uint8_t>(MsgType::kHeartbeat)), "existing peer heartbeat sent");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    Check(StatusInt("version_refused") == refused_before, "existing peer heartbeat not refused on reload: guard");
    SessionInfo listed{};
    Check(QueryList(requester, 0x2001, &listed), "players already there stay until they leave after a minimum change");
    Raw old2(port);
    SessionInfo os = BaseSession(0x4001, true);
    SetProps(os, 1, true, 2, false);
    Check(SendRegister(old2, os) && ExpectSilence(old2), "new too-old register refused after reload: red");
    Raw new4(port);
    SessionInfo ns = BaseSession(0x4002, true);
    SetProps(ns, 1, true, 4, true);
    Check(SendRegister(new4, ns) && WaitAck(new4, &ns, [&] { return SendRegister(new4, ns); }), "guard: new in-range register accepted after reload");
  }

  // The default starts at 2. A missing number counts as baseline 1.
  WriteFile(data_dir / "server.toml", base_cfg);
  Check(WaitRange(port, 2, 0xFFFFFFFFu), "default range starts at 2");
  {
    Raw old(port);
    SessionInfo os = BaseSession(0x5000, true);
    SetProps(os, 1, true, 1, false);
    Check(SendRegister(old, os) && ExpectSilence(old), "default refuses version 1");
  }
  {
    Raw any(port);
    SessionInfo as = BaseSession(0x5001, true);
    SetProps(as, 1, true, 99, false);
    Check(SendRegister(any, as) && WaitAck(any, &as, [&] { return SendRegister(any, as); }), "guard: absent range accepts a high number");
  }
  WriteFile(data_dir / "server.toml", base_cfg + "online_version_max = 1\n");
  Check(WaitRange(port, 1, 1), "maximum alone reloads as version 1");
  {
    Raw none(port);
    SessionInfo ns = BaseSession(0x6001, true);
    SetProps(ns, 1, false, 0, false);
    Check(SendRegister(none, ns) && WaitAck(none, &ns, [&] { return SendRegister(none, ns); }), "guard: missing number counts as baseline");
  }

  // Old readers: 469-byte details and 73-byte info layouts unchanged.
  {
    Raw c(port);
    uint8_t dq[sizeof(br::DetailsMsg)] = {};
    auto* dh = reinterpret_cast<br::Header*>(dq);
    dh->magic = br::kMagic;
    dh->version = br::kVersion;
    dh->type = br::kDetailsQuery;
    const uint32_t token = 0x7777u;
    std::memcpy(dq + sizeof(br::Header), &token, 4);
    uint8_t buf[2048] = {};
    int n = 0;
    Check(Answered(c, [&] { return c.Send(dq, sizeof(dq)); },
                   [&](const uint8_t* got, int len) {
                     std::memcpy(buf, got, size_t(len));
                     n = len;
                     return true;
                   }),
          "old details query answered");
    Check(n == int(sizeof(br::DetailsMsg)), "guard: old 469-byte details reader size unchanged");
    if (n == int(sizeof(br::DetailsMsg))) {
      br::DetailsMsg d{};
      std::memcpy(&d, buf, sizeof(d));
      Check(d.hdr.type == br::kDetails && d.token == token && std::string(d.name) == "Version Test Relay",
            "guard: old details reader parses relay fields");
    }
    OldInfoMsg iq{};
    iq.magic = 0x3230434Du;
    iq.version = 5;
    iq.type = 20;
    iq.token = 0x8888u;
    uint8_t ibuf[2048] = {};
    int in = 0;
    Check(Answered(c, [&] { return c.Send(&iq, sizeof(iq)); },
                   [&](const uint8_t* got, int len) {
                     // A details answer to a repeated question may still be on its way.
                     if (len == int(sizeof(br::DetailsMsg))) return false;
                     std::memcpy(ibuf, got, size_t(len));
                     in = len;
                     return true;
                   }),
          "old info query answered");
    Check(in == int(sizeof(OldInfoMsg)), "guard: old 73-byte info reader size unchanged");
    if (in == int(sizeof(OldInfoMsg))) {
      OldInfoMsg ia{};
      std::memcpy(&ia, ibuf, sizeof(ia));
      Check(ia.type == 21 && ia.token == 0x8888u && std::string(ia.name) == "Version Test Relay",
            "guard: old info reader parses relay fields");
    }
  }

  RoomPickChecks();
  WriteFile(data_dir / "server.toml", base_cfg + "online_version_min = 2\nonline_version_max = 3\n");
  Check(WaitRange(port, 2, 3, 6000), "range restored for the host list checks");
  RoomListChecks(port);
  CountChecks(port);

  namespace ov = larecomp::online_version;
  for (const uint32_t minimum : {2u, 3u}) {
    WriteFile(data_dir / "server.toml", base_cfg + "online_version_min = " + std::to_string(minimum) + "\nonline_version_max = 3\n");
    Check(WaitRange(port, minimum, 3, 6000), "the relay publishes the configured minimum");
    const auto answer = AskRange(port, 0x9100 + minimum);
    const ov::Range range{answer.min, answer.max, answer.answered};
    Raw old(port);
    if (minimum == 2) {
      SessionInfo ack{};
      Check(ov::Compare(2, range) == ov::Fit::kFits && RegisterNew(old, 0x9200, 1, true, 2, false, &ack),
            "a released game can register while version 2 is accepted");
    } else {
      const auto fit = ov::Compare(2, range);
      Check(fit == ov::Fit::kTooOld && std::string(ov::Message(fit)) == ov::kTooOldText,
            "a released game sees the update message from the new range");
      SessionInfo session = BaseSession(0x9201, true);
      SetProps(session, 1, true, 2, false);
      Check(SendRegister(old, session) && ExpectSilence(old), "the relay refuses a fresh version 2 registration");
      Raw current(port);
      SessionInfo ack{};
      Check(RegisterNew(current, 0x9202, 1, true, 3, false, &ack), "version 3 can still register");
    }
  }

  std::raise(SIGTERM);
  for (int i = 0; i < 1000 && relay_rc.load() == -1; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  Check(relay_rc.load() != -1, "relay stops on SIGTERM");
  if (relay_rc.load() != -1) relay.join();
  const std::string log = capture.Finish();
  Check(log.find("online version range: 2..3") != std::string::npos, "log reports the version range");
  Check(log.find("online_version_min must be at most online_version_max") != std::string::npos &&
            log.find("keeping last good settings") != std::string::npos,
        "invalid reload is logged and keeps last good settings: red");
  size_t refusals = 0, pos = 0;
  while ((pos = log.find("online version ", pos)) != std::string::npos) {
    if (log.compare(pos, 20, "online version range") != 0) ++refusals;
    pos += 15;
  }
  Check(refusals >= 1 && refusals <= 3, "refusal log is bounded under a burst: red");
  Check(relay_rc.load() == 0, "relay exits 0 on SIGTERM");
  fs::remove_all(root);
  std::printf("relay version: %d failure(s)\n", g_failures);
  std::fflush(stdout);
  std::_Exit(g_failures ? 1 : 0);
}

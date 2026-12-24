// Limit checks for the relay: the shared answer budget for stateless queries,
// the per-address and relay-wide fan-out budgets, a full room at 20 states a
// second, a join into a full room, the per-address peer cap and the HTTP
// workers under silent connections. Runs the relay in a thread on loopback
// with a temporary data directory; nothing outside this machine is contacted.
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_host_env.h"
#include "../test_log_capture.h"

#include <cstdlib>
#include <memory>

namespace {

bool PortPairFree(uint16_t port) {
  if (port == 0 || port >= 65535) return false;
  socket_t u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (u == INVALID_SOCKET) return false;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7f000001);
  a.sin_port = htons(port);
  bool ok = bind(u, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
  LARECOMP_CLOSESOCK(u);
  if (!ok) return false;
  socket_t t = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (t == INVALID_SOCKET) return false;
  int yes = 1;
  setsockopt(t, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
  sockaddr_in b{};
  b.sin_family = AF_INET;
  b.sin_addr.s_addr = htonl(0x7f000001);
  b.sin_port = htons(static_cast<uint16_t>(port + 1));
  ok = bind(t, reinterpret_cast<sockaddr*>(&b), sizeof(b)) == 0;
  LARECOMP_CLOSESOCK(t);
  return ok;
}

uint16_t PickPortPair() {
  const uint32_t seed = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  for (int i = 0; i < 400; ++i) {
    const uint16_t port = static_cast<uint16_t>(20000 + ((seed + static_cast<uint32_t>(i) * 89) % 40000));
    if (PortPairFree(port)) return port;
  }
  return 0;
}

void WriteFile(const fs::path& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

sockaddr_in LoopbackAddr(uint32_t host_order_ip, uint16_t port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(host_order_ip);
  a.sin_port = htons(port);
  return a;
}

socket_t UdpClient() {
  socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return INVALID_SOCKET;
  sockaddr_in local = LoopbackAddr(0x7f000001, 0);
  if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
    LARECOMP_CLOSESOCK(s);
    return INVALID_SOCKET;
  }
  int big = 4 * 1024 * 1024;
  setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&big), sizeof(big));
  return s;
}

void Sleep(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// One game on the wire: registers, answers pings, relays and counts deliveries.
struct Player {
  socket_t sock = INVALID_SOCKET;
  uint64_t sid = 0;
  uint32_t vip = 0;
  sockaddr_in relay{};
  uint64_t delivered = 0;

  ~Player() {
    if (sock != INVALID_SOCKET) LARECOMP_CLOSESOCK(sock);
  }

  void Answer(const uint8_t* buf, int n, const sockaddr_in& from) {
    const auto* h = reinterpret_cast<const MsgHeader*>(buf);
    if (n >= static_cast<int>(sizeof(PingMsg)) && h->type == static_cast<uint8_t>(MsgType::kPing)) {
      PingMsg pong{};
      pong.hdr.magic = kMagic;
      pong.hdr.version = kProtocolVersion;
      pong.hdr.type = static_cast<uint8_t>(MsgType::kPong);
      pong.token = reinterpret_cast<const PingMsg*>(buf)->token;
      sendto(sock, reinterpret_cast<const char*>(&pong), sizeof(pong), 0,
             reinterpret_cast<const sockaddr*>(&from), sizeof(from));
    }
  }

  bool Register(uint64_t id, uint16_t port, const char* tag, bool host = false, int timeout_ms = 1500,
                uint32_t version = 2, bool once = false) {
    sid = id;
    sock = UdpClient();
    if (sock == INVALID_SOCKET) return false;
    relay = LoopbackAddr(0x7f000001, port);
    RegisterMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = static_cast<uint8_t>(MsgType::kRegister);
    m.session.session_id = sid;
    m.session.props[m.session.prop_count++] = {kOnlineVersionPropId, version};
    std::snprintf(m.session.gamertag, sizeof(m.session.gamertag), "%s", tag);
    std::snprintf(m.session.name, sizeof(m.session.name), "Session %s", tag);
    m.session.max_players = 32;
    m.session.cur_players = 1;
    m.session.is_host = host ? 1 : 0;
    if (sendto(sock, reinterpret_cast<const char*>(&m), sizeof(m), 0,
               reinterpret_cast<const sockaddr*>(&relay), sizeof(relay)) != static_cast<int>(sizeof(m)))
      return false;
    const auto deadline = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto again = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (http::Clock::now() < deadline) {
      if (!once && std::chrono::steady_clock::now() >= again) {  // lost on a busy machine: ask again
        again += std::chrono::milliseconds(500);
        sendto(sock, reinterpret_cast<const char*>(&m), sizeof(m), 0, reinterpret_cast<const sockaddr*>(&relay),
               sizeof(relay));
      }
      if (!http::Ready(sock, false, (std::min)(deadline, http::Clock::now() + std::chrono::milliseconds(50))))
        continue;
      uint8_t buf[2048];
      sockaddr_in from{};
      socklen_t fl = sizeof(from);
      const int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                              reinterpret_cast<sockaddr*>(&from), &fl));
      if (n < static_cast<int>(sizeof(MsgHeader))) continue;
      const auto* h = reinterpret_cast<const MsgHeader*>(buf);
      if (h->magic != kMagic || h->version != kProtocolVersion) continue;
      if (h->type == static_cast<uint8_t>(MsgType::kPing)) {
        Answer(buf, n, from);
      } else if (h->type == static_cast<uint8_t>(MsgType::kRegisterAck) &&
                 n >= static_cast<int>(sizeof(RegisterMsg))) {
        vip = reinterpret_cast<const RegisterMsg*>(buf)->session.virtual_ip;
        http::Nonblocking(sock);
        return true;
      }
    }
    return false;
  }

  bool Send(uint32_t dest_vip, uint16_t src_port, uint32_t token) {
    uint8_t out[sizeof(RelayMsg) + sizeof(token)];
    auto* rm = reinterpret_cast<RelayMsg*>(out);
    rm->hdr.magic = kMagic;
    rm->hdr.version = kProtocolVersion;
    rm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    rm->addr = dest_vip;
    rm->src_port = src_port;
    rm->inner_len = sizeof(token);
    std::memcpy(out + sizeof(RelayMsg), &token, sizeof(token));
    return sendto(sock, reinterpret_cast<const char*>(out), static_cast<int>(sizeof(out)), 0,
                  reinterpret_cast<const sockaddr*>(&relay), sizeof(relay)) == static_cast<int>(sizeof(out));
  }

  // Reads everything waiting; counts relayed deliveries and answers pings.
  void Drain() {
    for (;;) {
      uint8_t buf[2048];
      sockaddr_in from{};
      socklen_t fl = sizeof(from);
      const int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                              reinterpret_cast<sockaddr*>(&from), &fl));
      if (n < 0) break;
      if (n < static_cast<int>(sizeof(MsgHeader))) continue;
      const auto* h = reinterpret_cast<const MsgHeader*>(buf);
      if (h->magic != kMagic || h->version != kProtocolVersion) continue;
      if (h->type == static_cast<uint8_t>(MsgType::kRelayDeliver))
        ++delivered;
      else
        Answer(buf, n, from);
    }
  }

  void Unregister() {
    RegisterMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = static_cast<uint8_t>(MsgType::kUnregister);
    m.session.session_id = sid;
    sendto(sock, reinterpret_cast<const char*>(&m), sizeof(m), 0,
           reinterpret_cast<const sockaddr*>(&relay), sizeof(relay));
  }
};

using Players = std::vector<std::unique_ptr<Player>>;

bool RegisterMany(Players& out, int count, uint64_t base, uint16_t port, const char* tag) {
  for (int i = 0; i < count; ++i) {
    auto p = std::make_unique<Player>();
    if (!p->Register(base + static_cast<uint64_t>(i), port, tag)) return false;
    out.push_back(std::move(p));
  }
  return true;
}

void DrainAll(Players& players) {
  for (auto& p : players) p->Drain();
}

uint64_t TotalDelivered(const Players& players) {
  uint64_t t = 0;
  for (const auto& p : players) t += p->delivered;
  return t;
}

std::string HttpGetFrom(uint16_t port, const std::string& path, uint32_t from_ip, int timeout_ms) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return "";
  sockaddr_in local = LoopbackAddr(from_ip, 0);
  sockaddr_in dst = LoopbackAddr(0x7f000001, port);
  std::string response;
  if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0 &&
      connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == 0) {
    const auto deadline = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
    const std::string req = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
    if (http::Send(s, req.data(), req.size(), deadline)) {
      char buf[4096];
      while (http::Ready(s, false, deadline)) {
        const int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        response.append(buf, static_cast<size_t>(n));
      }
    }
  }
  LARECOMP_CLOSESOCK(s);
  return response;
}

// Peers the relay holds right now, from its own counter.
size_t PeerCount(uint16_t http_port) {
  const std::string r = HttpGetFrom(http_port, "/status", 0x7f000001, 3000);
  const size_t at = r.find("\"peers\":");
  if (at == std::string::npos) return static_cast<size_t>(-1);
  return static_cast<size_t>(std::strtoull(r.c_str() + at + 8, nullptr, 10));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  RaiseOpenFileLimit();
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", name);
      ++failures;
    }
  };
#ifndef LARECOMP_RELAY_TESTING
  std::printf("SKIP: relay_limits_test needs the relay built with LARECOMP_RELAY_TESTING\n");
  return 0;
#else
  const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const fs::path root = fs::temp_directory_path() / ("larecomp_relay_limits_" + unique);
  const fs::path data_dir = root / "data";
  const fs::path mods_dir = root / "mods";
  fs::create_directories(data_dir);
  fs::create_directories(mods_dir / "m");
  WriteFile(mods_dir / "m" / "a.bin", "hello");
  const uint16_t port = PickPortPair();
  check(port != 0, "found a loopback port pair");
  if (!port) return 1;
  const uint16_t http_port = static_cast<uint16_t>(port + 1);
  g_identity_reload_ms.store(100);
  auto write_config = [&](const std::string& extra) {
    WriteFile(data_dir / "server.toml",
              "name = \"Limits Test\"\nidentity_master_key = \"\"\nmods_dir = \"" +
                  mods_dir.generic_string() + "\"\n" + extra);
    Sleep(700);  // the relay re-reads its settings every 100 ms
  };
  write_config("max_peers_per_ip = 64\nlimit_unanswered_pps = 0\n");

  TestLogCapture capture(root / "relay.log");
  std::vector<std::string> arg_text = {"larecomp_relay_server", "--bind", "127.0.0.1", "--port",
                                       std::to_string(port), "--data-dir", data_dir.string()};
  std::vector<char*> args;
  for (auto& s : arg_text) args.push_back(s.data());
  std::atomic<int> relay_rc{-1};
  std::thread relay([&] { relay_rc = larecomp_relay_program_main(static_cast<int>(args.size()), args.data()); });
  {
    bool up = false;
    for (int i = 0; i < 100 && !up; ++i) {
      up = HttpGetFrom(http_port, "/status", 0x7f000001, 500).find("200 OK") != std::string::npos;
      if (!up) Sleep(50);
    }
    check(up, "relay starts");
    if (!up) std::_Exit(1);
  }

  // Item: stateless answers share one budget over every source address. One
  // address stays under its own 120 a second, so only the shared budget limits.
  {
    g_test_stateless_cap.store(30);
    socket_t s = UdpClient();
    sockaddr_in dst = LoopbackAddr(0x7f000001, port);
    larecomp::browser::DetailsMsg q{};
    q.hdr.magic = larecomp::browser::kMagic;
    q.hdr.version = larecomp::browser::kVersion;
    q.hdr.type = larecomp::browser::kDetailsQuery;
    for (uint32_t i = 0; i < 100; ++i) {
      q.token = 1000 + i;
      sendto(s, reinterpret_cast<const char*>(&q), sizeof(q), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
    }
    int answers = 0;
    const auto until = http::Clock::now() + std::chrono::milliseconds(600);
    while (http::Ready(s, false, until)) {
      uint8_t buf[2048];
      const int n = static_cast<int>(recv(s, reinterpret_cast<char*>(buf), sizeof(buf), 0));
      if (n >= static_cast<int>(sizeof(larecomp::browser::DetailsMsg))) ++answers;
      else if (n <= 0) break;
    }
    LARECOMP_CLOSESOCK(s);
    g_test_stateless_cap.store(20000);
    check(answers > 0 && answers <= 65, "stateless answers stop at the shared budget");
  }

  // Item: peers behind one address share a budget. Three peers offer 300
  // packets in a burst to a fourth; the address budget (100 a second) lets
  // about 100 through.
  {
    write_config("max_peers_per_ip = 64\nlimit_unanswered_pps = 0\nlimit_ip_pps = 100\n");
    Players ps;
    check(RegisterMany(ps, 4, 0xA100000000000000ull, port, "Ip"), "four peers register for the address budget");
    if (ps.size() == 4) {
      for (int k = 0; k < 100; ++k)
        for (int i = 0; i < 3; ++i) ps[static_cast<size_t>(i)]->Send(ps[3]->vip, 3074, static_cast<uint32_t>(k));
      Sleep(300);
      DrainAll(ps);
      check(ps[3]->delivered >= 60 && ps[3]->delivered <= 160,
            "one address cannot relay more than its shared budget");
    }
    for (auto& p : ps) p->Unregister();
    Sleep(200);
  }

  // Item: the relay-wide broadcast budget. Five peers; copies per second are
  // capped at 12, so two broadcasts of four copies fit and the rest do not.
  {
    write_config("max_peers_per_ip = 64\nlimit_unanswered_pps = 0\nlimit_fanout_pps = 12\nlimit_ip_pps = 0\n");
    Players ps;
    check(RegisterMany(ps, 5, 0xA200000000000000ull, port, "Fan"), "five peers register for the fan-out budget");
    if (ps.size() == 5) {
      // Two-way traffic puts everyone in one room so broadcasts reach all.
      for (size_t i = 0; i < 5; ++i)
        for (size_t j = 0; j < 5; ++j)
          if (i != j) ps[i]->Send(ps[j]->vip, 3074, 1);
      Sleep(400);
      DrainAll(ps);
      const uint64_t before = TotalDelivered(ps);
      for (int k = 0; k < 10; ++k) {
        uint8_t out[sizeof(RelayMsg) + 4]{};
        auto* rm = reinterpret_cast<RelayMsg*>(out);
        rm->hdr.magic = kMagic;
        rm->hdr.version = kProtocolVersion;
        rm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
        rm->addr = 0;
        rm->src_port = 3074;
        rm->inner_len = 4;
        sendto(ps[0]->sock, reinterpret_cast<const char*>(out), sizeof(out), 0,
               reinterpret_cast<const sockaddr*>(&ps[0]->relay), sizeof(ps[0]->relay));
      }
      Sleep(300);
      DrainAll(ps);
      const uint64_t copies = TotalDelivered(ps) - before;
      check(copies >= 4 && copies <= 20, "broadcast copies stop at the relay-wide budget");
    }
    for (auto& p : ps) p->Unregister();
    Sleep(200);
  }

  // Item: a full 31-player room on one address at 20 states a second to each
  // other player is never throttled by the default budgets (about 18600
  // packets in the second). A 32nd player joins by sending to the 30 players
  // who have not answered it yet, 20 times a second.
  {
    // The limits the relay starts with, written out so earlier phases do not carry over.
    const Identity def;
    Bucket shared;
    for (int room = 0; room < 4; ++room)
      check(shared.TakeCopies(def.limit_ip_pps, 1000, 31 * 30 * 20),
            "one address covers four full rooms at 20 states a second");
    write_config("max_peers_per_ip = 64\nlimit_peer_pps = " + std::to_string(def.limit_peer_pps) +
                 "\nlimit_unanswered_pps = " + std::to_string(def.limit_unanswered_pps) +
                 "\nlimit_ip_pps = " + std::to_string(def.limit_ip_pps) +
                 "\nlimit_fanout_pps = " + std::to_string(def.limit_fanout_pps) + "\n");
    Players ps;
    check(RegisterMany(ps, 32, 0xA300000000000000ull, port, "Room"), "32 peers register for the full-room check");
    if (ps.size() == 32) {
      const size_t room = 31;
      for (size_t i = 0; i < room; ++i)
        for (size_t j = 0; j < room; ++j)
          if (i != j) ps[i]->Send(ps[j]->vip, 3074, 0);  // the room links up
      Sleep(500);
      DrainAll(ps);
      const uint64_t base = TotalDelivered(ps);
      uint64_t sent = 0;
      for (int round = 0; round < 20; ++round) {
        const auto t0 = http::Clock::now();
        for (size_t i = 0; i < room; ++i)
          for (size_t j = 0; j < room; ++j)
            if (i != j && ps[i]->Send(ps[j]->vip, 3074, static_cast<uint32_t>(round))) ++sent;
        for (int d = 0; d < 10; ++d) {
          DrainAll(ps);
          Sleep(5);
        }
        const auto spent = http::Clock::now() - t0;
        if (spent < std::chrono::milliseconds(50))
          Sleep(static_cast<int>(50 - std::chrono::duration_cast<std::chrono::milliseconds>(spent).count()));
      }
      Sleep(200);
      DrainAll(ps);
      const uint64_t got = TotalDelivered(ps) - base;
      std::printf("full room: %llu of %llu delivered\n", static_cast<unsigned long long>(got),
                  static_cast<unsigned long long>(sent));
      check(sent == 31ull * 30 * 20 && got * 100 >= sent * 99, "a full room at 20 states a second is relayed whole");

      // The 32nd player joins: the 30 players it sends to have not answered it.
      const uint64_t joined_base = TotalDelivered(ps);
      uint64_t join_sent = 0;
      for (int round = 0; round < 20; ++round) {
        for (size_t j = 0; j < 30; ++j)
          if (ps[31]->Send(ps[j]->vip, 3074, static_cast<uint32_t>(round))) ++join_sent;
        for (int d = 0; d < 10; ++d) {
          DrainAll(ps);
          Sleep(5);
        }
      }
      Sleep(200);
      DrainAll(ps);
      const uint64_t joined = TotalDelivered(ps) - joined_base;
      std::printf("join: %llu of %llu delivered\n", static_cast<unsigned long long>(joined),
                  static_cast<unsigned long long>(join_sent));
      check(join_sent == 600 && joined * 100 >= join_sent * 95,
            "a join into a full room is not cut off by the unanswered budget");
    }
    for (auto& p : ps) p->Unregister();
    Sleep(300);
  }

  {
    write_config("online_version_min = 1\n");
    Players ps;
    check(RegisterMany(ps, 17, 0xA350000000000000ull, port, "Small"), "17 peers register");
    Player legacy;
    const bool joined = legacy.Register(0xA350000000000020ull, port, "Legacy", false, 1500, 1);
    check(joined, "version 1 joins while allowed");
    if (ps.size() == 17 && joined) {
      auto link = [&](Player& guest) {
        ps[0]->Send(guest.vip, 3074, 1);
        guest.Send(ps[0]->vip, 3074, 2);
      };
      for (size_t i = 1; i < 15; ++i) link(*ps[i]);
      link(legacy);
      Sleep(200);
      DrainAll(ps);
      legacy.Drain();
      check(ps[0]->delivered == 15 && legacy.delivered == 1, "16 players share a mixed room");
      link(*ps[15]);
      Sleep(200);
      DrainAll(ps);
      check(ps[0]->delivered == 15 && ps[15]->delivered == 0, "the seventeenth stays outside");

      write_config("online_version_min = 2\n");
      check(HttpGetFrom(http_port, "/status", 0x7f000001, 3000).find("\"online_version_min\":2") !=
                std::string::npos, "minimum raised to 2");
      link(legacy);
      link(*ps[15]);
      Sleep(200);
      DrainAll(ps);
      legacy.Drain();
      check(legacy.delivered == 2 && ps[15]->delivered == 0,
            "the registered version 1 player and the cap survive reload");
      legacy.Unregister();
      Sleep(300);
      link(*ps[15]);
      link(*ps[16]);
      Sleep(200);
      DrainAll(ps);
      check(ps[0]->delivered == 18 && ps[15]->delivered == 1 && ps[16]->delivered == 1,
            "the room grows to 17 after the version 1 player leaves");
    }
    for (auto& p : ps) p->Unregister();
    Sleep(300);
  }

  // Item: at the address cap an idle peer makes room; a playing one never does.
  {
    write_config("max_peers_per_ip = 4\nlimit_unanswered_pps = 0\n");
    g_test_evict_min_age_ms.store(0);
    g_test_evictions.store(0);
    Players ps;
    check(RegisterMany(ps, 4, 0xA400000000000000ull, port, "Cap"), "four peers fill the address cap");
    if (ps.size() == 4) {
      // Peers 0 and 1 play (two-way traffic); 2 and 3 only registered.
      ps[0]->Send(ps[1]->vip, 3074, 1);
      ps[1]->Send(ps[0]->vip, 3074, 1);
      Sleep(200);
      DrainAll(ps);
      Player extra;
      check(extra.Register(0xA400000000000010ull, port, "Newcomer"), "a newcomer gets in at the cap");
      check(g_test_evictions.load() == 1, "one idle peer was dropped for the newcomer");
      Sleep(700);  // /status counts peers from the 500 ms snapshot
      check(PeerCount(http_port) == 4, "the address still holds its cap");
      ps[0]->Send(ps[1]->vip, 3074, 2);
      Sleep(100);
      ps[1]->Drain();
      check(ps[1]->delivered >= 2, "the playing peers were not dropped");
      Player extra2;
      check(extra2.Register(0xA400000000000011ull, port, "Newcomer2"), "a second newcomer gets in");
      Player extra3;
      check(extra3.Register(0xA400000000000012ull, port, "Newcomer3"), "a third newcomer gets in");
      // Now both playing peers and the two newest idle ones fill the cap.
      Player extra4;
      check(extra4.Register(0xA400000000000013ull, port, "Newcomer4"), "an idle peer gives way again");
      ps[0]->Send(ps[1]->vip, 3074, 3);
      Sleep(100);
      ps[1]->Drain();
      check(ps[1]->delivered >= 3, "playing peers survive every eviction");
      extra.Unregister();
      extra2.Unregister();
      extra3.Unregister();
      extra4.Unregister();
    }
    // With every slot held by a playing peer the newcomer is refused.
    for (auto& p : ps) p->Unregister();
    Sleep(300);
    Players busy;
    check(RegisterMany(busy, 4, 0xA500000000000000ull, port, "Busy"), "four peers refill the cap");
    if (busy.size() == 4) {
      for (size_t i = 0; i < 4; ++i)
        for (size_t j = 0; j < 4; ++j)
          if (i != j) busy[i]->Send(busy[j]->vip, 3074, 1);
      Sleep(200);
      Player late;
      check(!late.Register(0xA500000000000010ull, port, "Late", false, 800, 2, true),
            "a newcomer is refused when every peer of the address is playing");
    }
    for (auto& p : busy) p->Unregister();
    g_test_evict_min_age_ms.store(5000);
    Sleep(300);
  }

  // Item: three silent connections from each of three addresses must not stop
  // a fourth address from fetching the mod manifest.
  {
    write_config("max_peers_per_ip = 64\n");
    std::vector<socket_t> silent;
    for (uint32_t host = 2; host <= 4; ++host) {
      for (int k = 0; k < 3; ++k) {
        socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in local = LoopbackAddr(0x7f000000u + host, 0);
        sockaddr_in dst = LoopbackAddr(0x7f000001, http_port);
        if (s != INVALID_SOCKET && bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0 &&
            connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == 0)
          silent.push_back(s);
        else if (s != INVALID_SOCKET)
          LARECOMP_CLOSESOCK(s);
      }
    }
    Sleep(200);
    check(silent.size() == 9, "nine silent connections open");
    const std::string r = HttpGetFrom(http_port, "/mods/manifest", 0x7f000005, 3000);
    check(r.find("200 OK") != std::string::npos, "the manifest is served while workers would be held");
    for (socket_t s : silent) LARECOMP_CLOSESOCK(s);
  }

  std::raise(SIGTERM);
  const auto join_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (relay_rc.load() == -1 && std::chrono::steady_clock::now() < join_deadline) Sleep(10);
  if (relay_rc.load() == -1) {
    std::fprintf(stderr, "FAIL: relay did not stop within 10 s after SIGTERM\n");
    std::_Exit(1);
  }
  relay.join();
  const std::string log = capture.Finish();
  for (size_t at = 0; (at = log.find("delivered", at)) != std::string::npos; ++at) {
    const size_t from = log.rfind('\n', at);
    const size_t to = log.find('\n', at);
    const std::string line = log.substr(from == std::string::npos ? 0 : from + 1,
                                        to == std::string::npos ? std::string::npos : to - from - 1);
    if (line.rfind("full room", 0) == 0 || line.rfind("join:", 0) == 0) std::printf("%s\n", line.c_str());
  }
  if (failures) std::fprintf(stderr, "relay log:\n%s\n", log.c_str());
  std::error_code ec;
  fs::remove_all(root, ec);
  std::printf("relay limits: %d failure(s)\n", failures);
  std::_Exit(failures ? 1 : 0);
#endif
}

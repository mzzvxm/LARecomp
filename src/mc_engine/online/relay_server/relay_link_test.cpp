// Friends across two linked relays (relay_link.h): the packets' rules, then two relay processes on loopback
// with made-up players who prove their names and use friends as the game does. No real server is contacted.
//
// Usage: relay_link_test [path-to-relay-server]
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_host_env.h"

#include <cstdlib>
#include <functional>

#include "relay_test_child.h"

namespace {

namespace nf = larecomp::friends;
namespace rl = larecomp::relay_link;
namespace ident = larecomp::identity;

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) std::printf("FAIL: %s\n", what), std::fflush(stdout), ++g_failed;
}

void Packets() {
  rl::Key key{}, other{};
  key.fill(7);
  other.fill(8);
  const uint64_t now = 1'800'000'000'000'000ull;
  rl::End hub(key, rl::Role::kHub), spoke(key, rl::Role::kSpoke), stranger(other, rl::Role::kSpoke);
  rl::Kind kind{};
  rl::From from;
  std::vector<uint8_t> body;
  const char text[] = "who is playing";
  auto seal = [&](rl::End& end, rl::Kind k, const void* data, size_t len, uint64_t at, uint64_t echo = 0) {
    return end.Seal(kMagic, kProtocolVersion, k, data, len, at, echo);
  };
  auto open = [&](rl::End& end, const std::vector<uint8_t>& packet, uint64_t at) {
    return end.Open(packet.data(), packet.size(), at, kind, body, from);
  };
  const auto sent = seal(spoke, rl::Kind::kMember, text, sizeof(text), now);
  Check(std::search(sent.begin(), sent.end(), text, text + sizeof(text) - 1) == sent.end(),
        "the body does not travel in the clear");
  Check(open(hub, sent, now) && kind == rl::Kind::kMember && body.size() == sizeof(text) &&
            !std::memcmp(body.data(), text, sizeof(text)),
        "the other end opens it");
  Check(from.boot == spoke.boot() && !from.current, "it names its sender's run and no run of the receiver yet");
  Check(open(hub, seal(spoke, rl::Kind::kAlive, nullptr, 0, now, hub.boot()), now) && from.current,
        "and one that answers this run says so");
  Check(!open(hub, sent, now), "the same packet again is dropped");
  Check(!open(spoke, sent, now), "a packet sent back to its sender is dropped");
  Check(!open(hub, seal(stranger, rl::Kind::kAlive, nullptr, 0, now), now), "another key opens nothing");
  auto changed = seal(spoke, rl::Kind::kAlive, nullptr, 0, now);
  for (size_t at = 9; at < changed.size(); ++at) {
    // The first nine bytes are the relay's header, which the relay reads before the link does.
    auto bad = changed;
    bad[at] ^= 1;
    Check(!open(hub, bad, now), "a changed byte is dropped");
  }
  auto newer = changed;
  newer[offsetof(rl::Head, link)] = rl::kLinkVersion + 1;
  Check(rl::OtherVersion(newer.data(), newer.size()) && !rl::OtherVersion(changed.data(), changed.size()) &&
            !open(hub, newer, now),
        "another version of the link is told apart and refused");
  Check(!open(hub, changed, now + 121'000'000), "an old packet is dropped");
  Check(open(hub, changed, now + 60'000'000), "clocks a minute apart are fine");
  const auto first = seal(spoke, rl::Kind::kAlive, nullptr, 0, now);
  const auto second = seal(spoke, rl::Kind::kAlive, nullptr, 0, now);
  Check(open(hub, second, now) && open(hub, first, now), "two packets of one moment, out of order, both arrive");

  // More packets than are remembered one by one: an older one is still refused.
  const auto early = seal(spoke, rl::Kind::kAlive, nullptr, 0, now + 1000);
  for (size_t i = 0; i < rl::kRemembered + 10; ++i)
    open(hub, seal(spoke, rl::Kind::kAlive, nullptr, 0, now + 2000 + i), now + 2000);
  Check(!open(hub, early, now + 3000), "a packet older than all that are remembered is dropped");

  // A clock set back by ten minutes on both machines: the link goes on.
  const uint64_t back = now - 600'000'000;
  const uint64_t run = spoke.boot();
  const auto after = seal(spoke, rl::Kind::kAlive, nullptr, 0, back);
  Check(spoke.boot() != run && open(hub, after, back), "after the clock went back the link goes on");
  rl::End restarted(key, rl::Role::kSpoke);
  Check(open(hub, seal(restarted, rl::Kind::kAlive, nullptr, 0, back - 30'000'000), back),
        "a restarted relay whose clock is a little behind is heard");

  nf::Member m;
  m.id.fill(3);
  m.nick = "Someone";
  m.room = 5;
  m.host_vip = 6;
  m.room_full = true;
  m.props = {{1, 2}, {3, 4}};
  nf::Member got;
  ident::Ticket ticket{}, proof{};
  ticket.sig[5] = 9;
  Check(rl::UnpackMember(rl::PackMember(m, &ticket), got, proof) && got.id == m.id && got.nick == m.nick &&
            got.room == 5 && got.host_vip == 6 && got.room_full && !got.guest && got.props.size() == 2 &&
            got.props[1].value == 4 && proof.sig[5] == 9,
        "a member arrives as it left, with its ticket");
  Check(rl::UnpackMember(rl::PackMember(m, nullptr), got, proof) && got.guest, "one without a ticket is a guest");
  auto cut = rl::PackMember(m, &ticket);
  cut.pop_back();
  Check(!rl::UnpackMember(cut, got, proof), "a cut member is refused");
  auto many = rl::PackMember(m, nullptr);
  many[offsetof(rl::MemberHead, prop_count)] = rl::kMaxProps + 1;
  many.resize(sizeof(rl::MemberHead) + (rl::kMaxProps + 1) * sizeof(larecomp::browser::Prop));
  Check(!rl::UnpackMember(many, got, proof), "one with too many properties is refused");
  nf::Id id{};
  uint8_t type = 0;
  const uint8_t* data = nullptr;
  size_t len = 0;
  Check(!rl::UnpackPlayer(rl::PackPlayer(m.id, 7, text, sizeof(text)), true, id, type, data, len),
        "only friends messages are passed on");
  const auto asked = rl::PackPlayer(m.id, nf::kSync, text, sizeof(text));
  const auto told = rl::PackPlayer(m.id, nf::kState, text, sizeof(text));
  Check(rl::UnpackPlayer(asked, true, id, type, data, len) && !rl::UnpackPlayer(asked, false, id, type, data, len) &&
            rl::UnpackPlayer(told, false, id, type, data, len) && !rl::UnpackPlayer(told, true, id, type, data, len),
        "each way has its own messages");
  auto short_one = asked;
  short_one.pop_back();
  Check(!rl::UnpackPlayer(short_one, true, id, type, data, len), "a message of the wrong length is refused");
}

// ---------------------------------------------------------------------------------------------------------

uint16_t FreePort(const std::vector<uint16_t>& used) {
  const uint32_t seed = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  for (int i = 0; i < 500; ++i) {
    const uint16_t p = static_cast<uint16_t>(20000 + ((seed + static_cast<uint32_t>(i) * 131) % 40000));
    bool clash = false;
    for (uint16_t u : used) clash = clash || (p <= u + 4 && u <= p + 4);
    if (clash) continue;
    bool ok = true;
    for (int tcp = 0; tcp < 2 && ok; ++tcp) {
      socket_t s = socket(AF_INET, tcp ? SOCK_STREAM : SOCK_DGRAM, tcp ? IPPROTO_TCP : IPPROTO_UDP);
      sockaddr_in a{};
      a.sin_family = AF_INET;
      a.sin_addr.s_addr = htonl(0x7f000001);
      a.sin_port = htons(static_cast<uint16_t>(p + tcp));
      ok = s != INVALID_SOCKET && bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
      if (s != INVALID_SOCKET) LARECOMP_CLOSESOCK(s);
    }
    if (ok) return p;
  }
  return 0;
}

std::string Status(uint16_t port) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return "";
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7f000001);
  a.sin_port = htons(static_cast<uint16_t>(port + 1));
  std::string response;
  const std::string request = "GET /status HTTP/1.1\r\nHost: localhost\r\n\r\n";
  const auto deadline = http::Clock::now() + std::chrono::seconds(2);
  if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 &&
      http::Send(s, request.data(), request.size(), deadline)) {
    char buf[4096];
    while (http::Ready(s, false, deadline)) {
      const int n = recv(s, buf, sizeof(buf), 0);
      if (n <= 0) break;
      response.append(buf, static_cast<size_t>(n));
    }
  }
  LARECOMP_CLOSESOCK(s);
  return response;
}

// A made-up game: registers, answers pings, proves its name and speaks friends.
struct Player {
  std::string nick;
  uint8_t secret[64]{};
  nf::Id id{};
  uint64_t sid = 0;
  uint16_t relay_port = 0;
  bool host = false;
  socket_t sock = INVALID_SOCKET;
  uint32_t vip = 0, seq = 0, action_seq = 0;
  uint8_t nonce[16]{};
  bool challenged = false;
  int proof_status = -1;
  std::map<nf::Id, nf::StateEntry> state;  // of the latest answer
  uint32_t state_seq = 0;
  std::string code;
  int reply_ok = -1;
  uint32_t reply_vip = 0;
  nf::ProfileData card{};
  bool have_card = false;
  // What the player's list holds.
  std::vector<nf::Id> friends, blocked, wanted;
  std::vector<std::string> codes;

  Player(const char* name, uint8_t seed_byte, uint64_t session) : nick(name), sid(session) {
    uint8_t seed[32];
    std::memset(seed, seed_byte, sizeof(seed));
    crypto_eddsa_key_pair(secret, id.data(), seed);
  }
  ~Player() {
    if (sock != INVALID_SOCKET) LARECOMP_CLOSESOCK(sock);
  }

  void Send(const void* data, size_t len) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(0x7f000001);
    to.sin_port = htons(relay_port);
    sendto(sock, static_cast<const char*>(data), static_cast<int>(len), 0, reinterpret_cast<sockaddr*>(&to),
           sizeof(to));
  }
  void Register(MsgType type) {
    RegisterMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = static_cast<uint8_t>(type);
    m.session.session_id = sid;
    m.session.props[m.session.prop_count++] = {kOnlineVersionPropId, 2};
    m.session.virtual_ip = vip;
    m.session.host_port = 31000;
    m.session.max_players = 4;
    m.session.cur_players = 1;
    m.session.is_host = host ? 1 : 0;
    std::snprintf(m.session.gamertag, sizeof(m.session.gamertag), "%s", nick.c_str());
    Send(&m, sizeof(m));
  }
  void Join(uint16_t port, bool hosting) {
    if (sock != INVALID_SOCKET) LARECOMP_CLOSESOCK(sock);
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    relay_port = port;
    host = hosting;
    vip = 0;
    challenged = false;
    proof_status = -1;
    state.clear();
    Register(MsgType::kRegister);
  }
  void Hello() {
    ident::HelloMsg q{};
    q.hdr.magic = kMagic;
    q.hdr.version = kProtocolVersion;
    q.hdr.type = ident::kHello;
    q.token = 1;
    Send(&q, sizeof(q));
  }
  void Prove(const uint8_t (&master_secret)[64]) {
    ident::ProofMsg q{};
    q.hdr.magic = kMagic;
    q.hdr.version = kProtocolVersion;
    q.hdr.type = ident::kProof;
    q.token = 2;
    std::memcpy(q.nonce, nonce, 16);
    std::snprintf(q.relay, sizeof(q.relay), "127.0.0.1:%u", unsigned(relay_port));
    q.ticket.body.version = ident::kTicketVersion;
    q.ticket.body.nick_len = static_cast<uint8_t>(nick.size());
    std::memcpy(q.ticket.body.nick, nick.data(), nick.size());
    std::memcpy(q.ticket.body.pubkey, id.data(), 32);
    q.ticket.body.expires = static_cast<uint64_t>(ident::NowUnix()) + 3600;
    const std::string t = ident::TicketMessage(q.ticket.body);
    crypto_eddsa_sign(q.ticket.sig, master_secret, reinterpret_cast<const uint8_t*>(t.data()), t.size());
    const std::string p = ident::ProofMessage(q.nonce, q.relay, q.ticket);
    crypto_eddsa_sign(q.sig, secret, reinterpret_cast<const uint8_t*>(p.data()), p.size());
    Send(&q, sizeof(q));
  }

  void Message(uint8_t type, const void* data, size_t len) {
    std::vector<uint8_t> body(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + len);
    nf::SignBody(type, body, secret);
    std::vector<uint8_t> out(sizeof(MsgHeader) + body.size());
    auto* h = reinterpret_cast<MsgHeader*>(out.data());
    h->magic = kMagic;
    h->version = kProtocolVersion;
    h->type = type;
    std::memcpy(out.data() + sizeof(MsgHeader), body.data(), body.size());
    Send(out.data(), out.size());
  }
  void Sync() {
    std::vector<nf::SyncEntry> entries;
    auto add = [&](nf::EntryKind kind, const uint8_t* who, size_t n) {
      nf::SyncEntry e{};
      e.kind = static_cast<uint8_t>(kind);
      std::memcpy(e.id, who, n);
      entries.push_back(e);
    };
    for (const auto& f : friends) add(nf::EntryKind::kFriend, f.data(), 32);
    for (const auto& f : blocked) add(nf::EntryKind::kBlocked, f.data(), 32);
    for (const auto& f : wanted) add(nf::EntryKind::kPendingOut, f.data(), 32);
    for (const auto& c : codes) add(nf::EntryKind::kCode, reinterpret_cast<const uint8_t*>(c.data()), c.size());
    nf::SyncHead head{};
    head.seq = ++seq;
    head.parts = 1;
    head.flags = nf::kSyncCodeEnabled;
    head.count = static_cast<uint8_t>(entries.size());
    std::vector<uint8_t> body(sizeof(head) + entries.size() * sizeof(nf::SyncEntry));
    std::memcpy(body.data(), &head, sizeof(head));
    if (!entries.empty())
      std::memcpy(body.data() + sizeof(head), entries.data(), entries.size() * sizeof(nf::SyncEntry));
    Message(nf::kSync, body.data(), body.size());
  }
  void Act(nf::Op op, const Player& target) {
    nf::ActionBody a{};
    a.seq = ++action_seq;
    a.op = static_cast<uint8_t>(op);
    std::memcpy(a.id, target.id.data(), 32);
    reply_ok = -1;
    reply_vip = 0;
    Message(nf::kAction, &a, sizeof(a));
  }

  void Receive() {
    for (;;) {
      if (sock == INVALID_SOCKET || !http::Ready(sock, false, http::Clock::now() + std::chrono::milliseconds(1))) return;
      uint8_t buf[2048];
      const int n = static_cast<int>(recv(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0));
      if (n < static_cast<int>(sizeof(MsgHeader))) return;
      const auto* h = reinterpret_cast<const MsgHeader*>(buf);
      const uint8_t* body = buf + sizeof(MsgHeader);
      const size_t len = static_cast<size_t>(n) - sizeof(MsgHeader);
      if (h->type == static_cast<uint8_t>(MsgType::kPing) && n >= static_cast<int>(sizeof(PingMsg))) {
        PingMsg pong = *reinterpret_cast<const PingMsg*>(buf);
        pong.hdr.type = static_cast<uint8_t>(MsgType::kPong);
        Send(&pong, sizeof(pong));
      } else if (h->type == static_cast<uint8_t>(MsgType::kRegisterAck) &&
                 n >= static_cast<int>(sizeof(RegisterMsg))) {
        vip = reinterpret_cast<const RegisterMsg*>(buf)->session.virtual_ip;
      } else if (h->type == ident::kChallenge && n >= static_cast<int>(sizeof(ident::ChallengeMsg))) {
        std::memcpy(nonce, reinterpret_cast<const ident::ChallengeMsg*>(buf)->nonce, 16);
        challenged = true;
      } else if (h->type == ident::kProofAck && n >= static_cast<int>(sizeof(ident::ProofAckMsg))) {
        proof_status = reinterpret_cast<const ident::ProofAckMsg*>(buf)->status;
      } else if (h->type == nf::kState && len >= sizeof(nf::StateHead)) {
        nf::StateHead head{};
        std::memcpy(&head, body, sizeof(head));
        if (head.status != nf::kStateOk || len != sizeof(head) + head.count * sizeof(nf::StateEntry)) continue;
        if (head.seq != state_seq || head.part == 0) state.clear();
        state_seq = head.seq;
        code.assign(head.code, strnlen(head.code, sizeof(head.code)));
        for (size_t i = 0; i < head.count; ++i) {
          nf::StateEntry e{};
          std::memcpy(&e, body + sizeof(head) + i * sizeof(e), sizeof(e));
          nf::Id who{};
          std::memcpy(who.data(), e.id, 32);
          state[who] = e;
        }
      } else if (h->type == nf::kReply && len == sizeof(nf::ReplyBody)) {
        nf::ReplyBody r{};
        std::memcpy(&r, body, sizeof(r));
        reply_ok = r.ok;
        reply_vip = r.host_vip;
      } else if (h->type == nf::kProfile && len == sizeof(nf::ProfileData)) {
        std::memcpy(&card, body, sizeof(card));
        have_card = true;
      }
    }
  }

  uint16_t Flags(const Player& other) const {
    const auto it = state.find(other.id);
    return it == state.end() ? 0 : it->second.flags;
  }
};

// Runs the players until `done` or `ms` are over: each keeps itself registered and syncs, as a game does, only
// more often.
bool Play(const std::vector<Player*>& players, int ms, const std::function<bool()>& done) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  auto next = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() < end) {
    if (std::chrono::steady_clock::now() >= next) {
      next = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
      for (Player* p : players) {
        if (p->vip) p->Register(MsgType::kHeartbeat);
        if (p->proof_status == ident::kProofOk) p->Sync();
      }
    }
    for (Player* p : players) p->Receive();
    if (done()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

bool Arrive(Player& p, uint16_t port, bool host, const uint8_t (&master)[64], const std::vector<Player*>& all) {
  p.Join(port, host);
  if (!Play(all, 4000, [&] { return p.vip != 0; })) return false;
  p.Hello();
  if (!Play(all, 4000, [&] { return p.challenged; })) return false;
  p.Prove(master);
  if (Play(all, 4000, [&] { return p.proof_status == ident::kProofOk; })) return true;
  std::printf("%s: proof answered %d\n", p.nick.c_str(), p.proof_status);
  return false;
}

void Write(const fs::path& file, const std::string& text) {
  std::ofstream(file, std::ios::binary) << text;
}

void TwoRelays(const fs::path& exe) {
  uint8_t master_secret[64], master_public[32], seed[32];
  std::memset(seed, 42, sizeof(seed));
  crypto_eddsa_key_pair(master_secret, master_public, seed);

  const auto root = fs::temp_directory_path() /
                    ("larecomp_relay_link_" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const uint16_t hub_port = FreePort({});
  const uint16_t spoke_port = FreePort({hub_port});
  const uint16_t odd_port = FreePort({hub_port, spoke_port});
  const std::string common = "identity_master_key = \"" + ident::ToHex(master_public, 32) +
                             "\"\nidentity_master = \"127.0.0.1:1\"\nlink_key_file = \"link.key\"\n";
  const std::string to_hub = "link_hub = \"127.0.0.1:" + std::to_string(hub_port) + "\"\n";
  for (const char* name : {"hub", "spoke", "odd"}) fs::create_directories(root / name);
  Write(root / "hub" / "server.toml", common);
  Write(root / "spoke" / "server.toml", common + to_hub);
  Write(root / "odd" / "server.toml", common + to_hub);
  const std::string key(64, 'a');
  Write(root / "hub" / "link.key", key + "\n");
  Write(root / "spoke" / "link.key", key + "\n");
  Write(root / "odd" / "link.key", std::string(64, 'b') + "\n");

  RelayChild hub, spoke, odd;
  Check(hub.Start(exe, hub_port, root / "hub", "hub"), "the hub starts");
  Check(spoke.Start(exe, spoke_port, root / "spoke", "spoke"), "the spoke starts");
  Check(odd.Start(exe, odd_port, root / "odd", "odd"), "a relay with another key starts");

  std::vector<Player*> all;
  auto linked = [&](uint16_t port, const char* what) {
    return Status(port).find(std::string("\"link\":\"") + what + "\"") != std::string::npos;
  };
  Check(Play(all, 12000, [&] { return linked(spoke_port, "spoke-up") && linked(hub_port, "hub-up"); }),
        "the link comes up");

  Player anna("Anna", 1, 0x1001), ben("Ben", 2, 0x1002), cara("Cara", 3, 0x1003), dan("Dan", 4, 0x1004);
  all = {&anna, &ben, &cara, &dan};
  Check(Arrive(anna, hub_port, true, master_secret, all), "Anna proves her name on the hub, hosting");
  Check(Arrive(ben, spoke_port, false, master_secret, all), "Ben on the spoke");
  Check(Arrive(cara, spoke_port, true, master_secret, all), "Cara on the spoke, hosting");

  // A request across, then friends.
  anna.wanted = {ben.id};
  Check(Play(all, 9000, [&] { return (ben.Flags(anna) & nf::kIncoming) != 0; }), "a request crosses the link");
  anna.wanted.clear();
  anna.friends = {ben.id, cara.id};
  ben.friends = {anna.id, cara.id};
  cara.friends = {anna.id, ben.id};
  const uint16_t here = nf::kMutual | nf::kOnline;
  Check(Play(all, 9000,
             [&] {
               return (anna.Flags(ben) & here) == here && (ben.Flags(anna) & here) == here &&
                      (cara.Flags(anna) & here) == here && (ben.Flags(cara) & here) == here;
             }),
        "friends on both relays see each other");
  Check(!(ben.Flags(anna) & (nf::kRoomOpen | nf::kInMyRoom)), "a room of the other relay is not offered");
  Check(!anna.code.empty() && !ben.code.empty(), "everyone has a friend code");

  anna.Act(nf::Op::kInvite, ben);
  Check(Play(all, 6000, [&] { return anna.reply_ok == 1; }), "an invite answers as always");
  Check(!Play(all, 3500, [&] { return (ben.Flags(anna) & nf::kInvited) != 0; }),
        "but is held back across the link");
  ben.Act(nf::Op::kJoin, anna);
  Check(Play(all, 6000, [&] { return ben.reply_ok != -1; }) && ben.reply_ok == 0 && !ben.reply_vip,
        "a join across the link is refused");

  nf::ProfileBody mine{};
  mine.seq = 1;
  std::snprintf(mine.about, sizeof(mine.about), "Night racer");
  anna.Message(nf::kProfile, &mine, sizeof(mine));
  nf::ProfileGetBody ask{};
  ask.seq = 1;
  std::memcpy(ask.id, anna.id.data(), 32);
  Play(all, 500, [] { return false; });
  ben.Message(nf::kProfileGet, &ask, sizeof(ask));
  Check(Play(all, 6000, [&] { return ben.have_card; }) && ben.card.known &&
            std::string(ben.card.about) == "Night racer",
        "a friend's card is read across the link");

  // A code typed on one relay finds its player on the other.
  Check(Arrive(dan, spoke_port, false, master_secret, all), "Dan on the spoke");
  dan.codes = {anna.code};
  Check(Play(all, 9000, [&] { return (dan.Flags(anna) & nf::kFromCode) != 0; }), "a friend code crosses");

  ben.blocked = {anna.id};
  Check(Play(all, 9000, [&] { return (anna.Flags(ben) & nf::kOnline) == 0; }), "blocked across the link");
  ben.blocked.clear();
  Check(Play(all, 9000, [&] { return (anna.Flags(ben) & here) == here; }), "and back");

  Check(!linked(odd_port, "spoke-up"), "the relay with another key never links");

  // The hub goes away: the spoke's own players still have friends.
  hub.Kill();
  Check(Play(all, 14000, [&] { return linked(spoke_port, "spoke-down"); }), "the spoke notices");
  anna.proof_status = -1;
  anna.vip = 0;
  ben.state.clear();
  Check(Play(all, 9000, [&] { return (ben.Flags(cara) & here) == here; }),
        "friends of the spoke still see each other");
  Check(!(ben.Flags(anna) & nf::kOnline), "and the hub's players are away");

  // And comes back on the same address.
  RelayChild again;
  Check(again.Start(exe, hub_port, root / "hub", "hub again"), "the hub starts again");
  Check(Play(all, 20000, [&] { return linked(spoke_port, "spoke-up"); }), "the spoke finds it");
  Check(Arrive(anna, hub_port, false, master_secret, all), "Anna is back");
  Check(Play(all, 9000, [&] { return (ben.Flags(anna) & here) == here && (anna.Flags(cara) & here) == here; }),
        "friends across again");

  again.Kill();
  spoke.Kill();
  odd.Kill();
  if (g_failed) {
    for (const char* name : {"hub", "spoke"}) {
      std::ifstream log(root / name / "relay.log");
      std::printf("--- %s\n", name);
      std::string line;
      for (int i = 0; i < 60 && std::getline(log, line); ++i) std::printf("%s\n", line.c_str());
    }
  }
  std::error_code ec;
  fs::remove_all(root, ec);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 2;
#endif
  fs::path exe;
  if (argc > 1) {
    exe = argv[1];
  } else {
#ifdef _WIN32
    exe = fs::path(argv[0]).parent_path() / "larecomp_relay_server.exe";
#else
    exe = fs::path(argv[0]).parent_path() / "larecomp_relay_server";
#endif
  }
  Packets();
  TwoRelays(exe);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}

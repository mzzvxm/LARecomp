// Friends across two linked relays (relay_link.h): the packets' rules, then two relay processes on loopback
// with made-up players who prove their names and use friends as the game does. No real server is contacted.
//
// Usage: relay_link_test [path-to-relay-server]
// The join hint checks move the clock of a relay run inside this program.
#ifndef LARECOMP_RELAY_TESTING
#define LARECOMP_RELAY_TESTING
#endif
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_host_env.h"

#include <cstdlib>
#include <functional>
#include <memory>
#include <thread>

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
  // Random, not from the clock: copies of the test started together would pick the same ports.
  const uint32_t seed = std::random_device{}();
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

// Whether a packet waits, without waiting for one: a wait of a millisecond lasts a whole timer tick on Windows,
// which for sixty players is a second.
bool Waiting(socket_t sock) {
  fd_set fds;
  FD_ZERO(&fds);
  FD_SET(sock, &fds);
  timeval none{};
  return select(static_cast<int>(sock + 1), &fds, nullptr, nullptr, &none) > 0;
}

// A made-up game: registers, answers pings, proves its name and speaks friends.
struct Player {
  std::string nick;
  uint8_t secret[64]{};
  nf::Id id{};
  uint64_t sid = 0;
  uint16_t relay_port = 0;
  bool host = false;
  bool can_move = false;  // a game that can join on the other relay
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
  std::vector<uint32_t> list;  // the rooms of the last host list
  bool have_list = false;
  nf::ActionBody last_act{};
  // What the player's list holds.
  std::vector<nf::Id> friends, blocked, wanted;
  std::vector<std::string> codes;
  // Whom the game trades data with: both ways, and the two are in one room.
  std::vector<const Player*> talks;

  // A question without an answer yet, asked again with each sync: it or the answer can be lost.
  std::function<bool()> unanswered;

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
  void Talk(uint32_t to) {
    uint8_t out[sizeof(RelayMsg) + 4]{};
    auto* m = reinterpret_cast<RelayMsg*>(out);
    m->hdr.magic = kMagic;
    m->hdr.version = kProtocolVersion;
    m->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    m->addr = to;
    m->src_port = 31000;
    m->inner_len = 4;
    Send(out, sizeof(out));
  }
  void Join(uint16_t port, bool hosting, bool announce = true) {
    if (sock != INVALID_SOCKET) LARECOMP_CLOSESOCK(sock);
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    relay_port = port;
    host = hosting;
    vip = 0;
    challenged = false;
    proof_status = -1;
    state.clear();
    if (announce) Register(MsgType::kRegister);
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
    q.ticket = TicketFor(nick, master_secret);
    const std::string p = ident::ProofMessage(q.nonce, q.relay, q.ticket);
    crypto_eddsa_sign(q.sig, secret, reinterpret_cast<const uint8_t*>(p.data()), p.size());
    Send(&q, sizeof(q));
  }

  std::vector<uint8_t> Signed(uint8_t type, const void* data, size_t len) const {
    std::vector<uint8_t> body(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + len);
    nf::SignBody(type, body, secret);
    return body;
  }
  void Message(uint8_t type, const void* data, size_t len) {
    const std::vector<uint8_t> body = Signed(type, data, len);
    std::vector<uint8_t> out(sizeof(MsgHeader) + body.size());
    auto* h = reinterpret_cast<MsgHeader*>(out.data());
    h->magic = kMagic;
    h->version = kProtocolVersion;
    h->type = type;
    std::memcpy(out.data() + sizeof(MsgHeader), body.data(), body.size());
    Send(out.data(), out.size());
  }
  void Sync() {
    const std::vector<uint8_t> body = SyncBody();
    Message(nf::kSync, body.data(), body.size());
  }
  std::vector<uint8_t> SyncBody() {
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
    head.flags = static_cast<uint8_t>(nf::kSyncCodeEnabled | (can_move ? nf::kSyncAcross : 0));
    head.count = static_cast<uint8_t>(entries.size());
    std::vector<uint8_t> body(sizeof(head) + entries.size() * sizeof(nf::SyncEntry));
    std::memcpy(body.data(), &head, sizeof(head));
    if (!entries.empty())
      std::memcpy(body.data() + sizeof(head), entries.data(), entries.size() * sizeof(nf::SyncEntry));
    return body;
  }
  // The nick server's ticket for this player, under `name`.
  ident::Ticket TicketFor(const std::string& name, const uint8_t (&master_secret)[64]) const {
    ident::Ticket t{};
    t.body.version = ident::kTicketVersion;
    t.body.nick_len = static_cast<uint8_t>(name.size());
    std::memcpy(t.body.nick, name.data(), name.size());
    std::memcpy(t.body.pubkey, id.data(), 32);
    t.body.expires = static_cast<uint64_t>(ident::NowUnix()) + 3600;
    const std::string m = ident::TicketMessage(t.body);
    crypto_eddsa_sign(t.sig, master_secret, reinterpret_cast<const uint8_t*>(m.data()), m.size());
    return t;
  }
  void Act(nf::Op op, const Player& target) {
    nf::ActionBody a{};
    a.seq = ++action_seq;
    a.op = static_cast<uint8_t>(op);
    std::memcpy(a.id, target.id.data(), 32);
    reply_ok = -1;
    reply_vip = 0;
    last_act = a;
    unanswered = [this, a] {
      if (reply_ok != -1) return false;
      Message(nf::kAction, &a, sizeof(a));  // the same number: it is done once
      return true;
    };
    unanswered();
  }

  // Picks a room in the server browser.
  void Pick(uint32_t host_vip) {
    larecomp::browser::TargetHintMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = larecomp::browser::kTargetHint;
    m.host_vip = host_vip;
    Send(&m, sizeof(m));
  }

  void Receive() {
    for (;;) {
      if (sock == INVALID_SOCKET || !Waiting(sock)) return;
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
      } else if (h->type == static_cast<uint8_t>(MsgType::kList) && n >= static_cast<int>(sizeof(ListMsg))) {
        ListMsg m{};
        std::memcpy(&m, buf, sizeof(m));
        if (n != static_cast<int>(sizeof(m) + m.count * sizeof(SessionInfo))) continue;
        list.clear();
        for (size_t i = 0; i < m.count; ++i) {
          SessionInfo si{};
          std::memcpy(&si, buf + sizeof(m) + i * sizeof(si), sizeof(si));
          list.push_back(si.virtual_ip);
        }
        have_list = true;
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

// The test in the place of the spoke: it has the key and can send what it likes.
struct FakeSpoke {
  rl::End end;
  socket_t sock = INVALID_SOCKET;
  sockaddr_in hub{};
  uint64_t hub_boot = 0;
  int answers = 0, replies = 0;
  std::vector<uint8_t> master;  // the nick server's key, sent with each keepalive

  FakeSpoke(const rl::Key& key, uint16_t port) : end(key, rl::Role::kSpoke) {
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    hub.sin_family = AF_INET;
    hub.sin_addr.s_addr = htonl(0x7f000001);
    hub.sin_port = htons(port);
  }
  ~FakeSpoke() { LARECOMP_CLOSESOCK(sock); }

  static uint64_t Now() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count());
  }
  void Send(rl::Kind kind, const void* data, size_t len) {
    const auto out = end.Seal(kMagic, kProtocolVersion, kind, data, len, Now(), hub_boot);
    sendto(sock, reinterpret_cast<const char*>(out.data()), static_cast<int>(out.size()), 0,
           reinterpret_cast<const sockaddr*>(&hub), sizeof(hub));
  }
  void Alive() { Send(rl::Kind::kAlive, master.data(), master.size()); }
  void Receive() {
    while (http::Ready(sock, false, http::Clock::now() + std::chrono::milliseconds(1))) {
      uint8_t buf[2048];
      const int n = static_cast<int>(recv(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0));
      if (n <= 0) return;
      rl::Kind kind{};
      rl::From from;
      std::vector<uint8_t> body;
      if (!end.Open(buf, static_cast<size_t>(n), Now(), kind, body, from) || !from.current) continue;
      hub_boot = from.boot;
      nf::Id id{};
      uint8_t type = 0;
      const uint8_t* data = nullptr;
      size_t len = 0;
      if (kind == rl::Kind::kAlive)
        ++answers;
      else if (rl::UnpackPlayer(body, false, id, type, data, len) && type == nf::kReply)
        ++replies;
    }
  }
  void Member(const Player& p, const std::string& name, const ident::Ticket* ticket) {
    nf::Member m;
    m.id = p.id;
    m.nick = name;
    m.room = 900;
    const auto packed = rl::PackMember(m, ticket);
    Send(rl::Kind::kMember, packed.data(), packed.size());
  }
  void From(const Player& p, uint8_t type, const std::vector<uint8_t>& signed_body) {
    const auto packed = rl::PackPlayer(p.id, type, signed_body.data(), signed_body.size());
    Send(rl::Kind::kFromPlayer, packed.data(), packed.size());
  }
};

// When the players next speak: kept between calls, so that a test of many short waits does not send more syncs
// than a player may.
std::chrono::steady_clock::time_point g_next_beat{};

// Runs the players until `done` or `ms` are over: each keeps itself registered and syncs, as a game does, only
// more often.
bool Play(const std::vector<Player*>& players, int ms, const std::function<bool()>& done) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < end) {
    if (std::chrono::steady_clock::now() >= g_next_beat) {
      g_next_beat = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
      for (Player* p : players) {
        if (p->vip) p->Register(MsgType::kHeartbeat);
        for (const Player* other : p->talks)
          if (p->vip && other->vip) p->Talk(other->vip);
        if (p->proof_status == ident::kProofOk) p->Sync();
        if (p->unanswered && !p->unanswered()) p->unanswered = nullptr;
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
  // Each step is asked again a few times, as a game does: a busy machine can lose a packet.
  auto step = [&](const std::function<void()>& ask, const std::function<bool()>& done) {
    for (int i = 0; i < 4; ++i) {
      ask();
      if (Play(all, 1000, done)) return true;
    }
    return false;
  };
  if (!step([&] { p.Register(MsgType::kRegister); }, [&] { return p.vip != 0; })) return false;
  if (!step([&] { p.Hello(); }, [&] { return p.challenged; })) return false;
  if (step([&] { p.Prove(master); }, [&] { return p.proof_status == ident::kProofOk; })) return true;
  std::printf("%s: proof answered %d\n", p.nick.c_str(), p.proof_status);
  return false;
}

void Write(const fs::path& file, const std::string& text) {
  std::ofstream(file, std::ios::binary) << text;
}

// The room a friends join leads to is first in the joiner's host list, which holds only three rooms.
bool AskList(Player& p, const std::vector<Player*>& all) {
  MsgHeader q{};
  q.magic = kMagic;
  q.version = kProtocolVersion;
  q.type = static_cast<uint8_t>(MsgType::kQuery);
  p.have_list = false;
  for (int i = 0; i < 3 && !p.have_list; ++i) {
    p.Send(&q, sizeof(q));
    Play(all, 1000, [&] { return p.have_list; });
  }
  return p.have_list && p.list.size() == 3;
}

// A player who proves its name before it registers, as one does past the few a relay lets in without a proof.
bool ProveThenJoin(Player& p, uint16_t port, bool host, const uint8_t (&master)[64], const std::vector<Player*>& all) {
  p.Join(port, host, false);
  auto step = [&](const std::function<void()>& ask, const std::function<bool()>& done) {
    for (int i = 0; i < 4; ++i) {
      ask();
      if (Play(all, 1000, done)) return true;
    }
    return false;
  };
  return step([&] { p.Hello(); }, [&] { return p.challenged; }) &&
         step([&] { p.Prove(master); }, [&] { return p.proof_status == ident::kProofOk; }) &&
         step([&] { p.Register(MsgType::kRegister); }, [&] { return p.vip != 0; });
}

// Three rooms with company and three with one player, on the relay at `port`.
struct OtherRooms {
  std::vector<std::unique_ptr<Player>> players;
  std::vector<uint32_t> active, alone;

  // Each proves a name: a relay lets only a few players a minute play from one address without one.
  bool Open(uint16_t port, uint64_t sid, const uint8_t (&master)[64], std::vector<Player*>& all) {
    for (int i = 0; i < 9; ++i) {
      const std::string name = "Room" + std::to_string(sid + i);
      players.push_back(std::make_unique<Player>(name.c_str(), static_cast<uint8_t>((sid >> 8) + i), sid + i));
      all.push_back(players.back().get());
      if (!ProveThenJoin(*players.back(), port, i < 6 && i % 2 == 0 ? true : i >= 6, master, all)) return false;
    }
    for (int i = 0; i < 6; i += 2) {
      players[i]->talks = {players[i + 1].get()};
      players[i + 1]->talks = {players[i].get()};
      active.push_back(players[i]->vip);
    }
    for (int i = 6; i < 9; ++i) alone.push_back(players[i]->vip);
    Play(all, 3000, [] { return false; });
    return true;
  }
  bool IsActive(uint32_t vip) const { return std::find(active.begin(), active.end(), vip) != active.end(); }
  void Close(std::vector<Player*>& all) {
    for (const auto& p : players) all.erase(std::find(all.begin(), all.end(), p.get()));
    players.clear();
  }
};

// A join that gives a room, and the list the game asks for next.
bool JoinThenList(Player& joiner, const Player& friend_, const std::vector<Player*>& all) {
  joiner.Act(nf::Op::kJoin, friend_);
  return Play(all, 6000, [&] { return joiner.reply_ok != -1; }) && joiner.reply_ok == 1 &&
         joiner.reply_vip == friend_.vip && AskList(joiner, all);
}

// One relay, run inside this program so that its clock can be moved.
void JoinHints() {
  uint8_t master_secret[64], master_public[32], seed[32];
  std::memset(seed, 42, sizeof(seed));
  crypto_eddsa_key_pair(master_secret, master_public, seed);
  const auto root = fs::temp_directory_path() /
                    ("larecomp_relay_hint_" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  Write(root / "server.toml", "identity_master_key = \"" + ident::ToHex(master_public, 32) +
                                  "\"\nidentity_master = \"127.0.0.1:1\"\n");
  const uint16_t port = FreePort({});
  g_test_session_timeout_ms.store(1000000000);
  g_test_link_ttl_ms.store(1000000000);
  g_test_together_ms.store(0);  // a room with a guest counts as active at once here
  std::vector<std::string> text = {"larecomp_relay_server", "--bind",     "127.0.0.1", "--port",
                                   std::to_string(port),    "--data-dir", root.string()};
  std::vector<char*> args;
  for (auto& s : text) args.push_back(s.data());
  std::atomic<int> rc{-1};
  std::thread relay([&] { rc = larecomp_relay_program_main(static_cast<int>(args.size()), args.data()); });

  Player anna("Anna", 1, 0x2001), fay("Fay", 6, 0x2006), stranger("Hal", 7, 0x2007);
  std::vector<Player*> all = {&anna, &fay, &stranger};
  Check(Arrive(anna, port, true, master_secret, all) && Arrive(fay, port, false, master_secret, all) &&
            Arrive(stranger, port, true, master_secret, all),
        "players of the one relay arrive");
  anna.friends = {fay.id};
  fay.friends = {anna.id};
  OtherRooms rooms;
  Check(rooms.Open(port, 0x6000, master_secret, all), "the other rooms open");
  Check(Play(all, 9000, [&] { return (fay.Flags(anna) & nf::kRoomOpen) != 0; }), "the friend's room is open");
  Check(AskList(fay, all) && rooms.IsActive(fay.list[0]), "without a join the friend waiting alone is not first");

  Check(JoinThenList(fay, anna, all) && fay.list[0] == anna.vip, "after a join the friend's room is first");

  const uint32_t picked = rooms.alone.empty() ? 0 : rooms.alone[0];
  fay.Pick(picked);
  Check(AskList(fay, all) && fay.list[0] == picked, "a room picked afterwards takes its place");
  fay.reply_ok = -1;
  fay.Message(nf::kAction, &fay.last_act, sizeof(fay.last_act));
  Check(Play(all, 3000, [&] { return fay.reply_ok == 1; }) && AskList(fay, all) && fay.list[0] == picked,
        "the join's answer sent again leaves the pick");

  fay.Act(nf::Op::kJoin, stranger);
  Check(Play(all, 6000, [&] { return fay.reply_ok != -1; }) && fay.reply_ok == 0 && AskList(fay, all) &&
            fay.list[0] == picked,
        "a refused join leaves the pick");

  Check(JoinThenList(fay, anna, all) && fay.list[0] == anna.vip, "a new join brings the friend's room back");
  g_test_now_offset_ms.fetch_add(50000);
  Check(AskList(fay, all) && fay.list[0] == anna.vip, "it stays for most of a minute");
  g_test_now_offset_ms.fetch_add(11000);
  Check(AskList(fay, all) && rooms.IsActive(fay.list[0]), "and is gone after the minute");

  std::raise(SIGTERM);
  for (int i = 0; i < 1000 && rc.load() == -1; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  Check(rc.load() == 0, "the relay stops");
  if (rc.load() != -1)
    relay.join();
  else
    relay.detach();
  std::error_code ec;
  fs::remove_all(root, ec);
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
  // Cara hosts, so her room's number differs from Anna's and only the relay check refuses this.
  Check(!(cara.Flags(anna) & nf::kRoomOpen), "nor is it offered to a player who hosts");
  cara.Act(nf::Op::kJoin, anna);
  Check(Play(all, 6000, [&] { return cara.reply_ok != -1; }) && cara.reply_ok == 0 && !cara.reply_vip,
        "a join across the link is refused");

  // A game that can move to the other relay: the hub's room is offered to it, with no address, and joined there.
  {
    Player eve("Eve", 8, 0x1008);
    eve.can_move = true;
    all.push_back(&eve);
    Check(Arrive(eve, spoke_port, false, master_secret, all), "Eve, whose game can move, on the spoke");
    eve.friends = {anna.id};
    anna.friends.push_back(eve.id);
    const uint16_t offered = nf::kRoomOpen | nf::kElsewhere;
    Check(Play(all, 9000, [&] { return (eve.Flags(anna) & offered) == offered; }), "a room across is offered to it");
    Check(!(ben.Flags(anna) & (nf::kRoomOpen | nf::kElsewhere)), "and still not to an older game");
    eve.Act(nf::Op::kJoin, anna);
    Check(Play(all, 6000, [&] { return eve.reply_ok != -1; }) && eve.reply_ok == 0 && !eve.reply_vip,
          "but not joined from where it is");
    anna.Act(nf::Op::kInvite, eve);
    Check(Play(all, 9000, [&] { return (eve.Flags(anna) & nf::kInvited) != 0; }), "an invite crosses to it");
    Check(Arrive(eve, hub_port, false, master_secret, all), "Eve moves to the hub");
    Check(Play(all, 12000,
               [&] { return (eve.Flags(anna) & (offered | nf::kInvited)) == (nf::kRoomOpen | nf::kInvited); }),
          "there the room is open and the invite still stands");
    eve.Act(nf::Op::kJoin, anna);
    Check(Play(all, 6000, [&] { return eve.reply_ok != -1; }) && eve.reply_ok == 1 && eve.reply_vip == anna.vip,
          "and the join gives that room");
    anna.friends.pop_back();
    all.pop_back();
  }

  // Two friends of the spoke, through the hub.
  Check(Play(all, 9000, [&] { return (ben.Flags(cara) & nf::kRoomOpen) != 0; }),
        "a friend's room on the spoke is open to join");
  cara.Act(nf::Op::kInvite, ben);
  Check(Play(all, 6000, [&] { return cara.reply_ok == 1; }) &&
            Play(all, 9000, [&] { return (ben.Flags(cara) & nf::kInvited) != 0; }),
        "an invite between players of the spoke arrives");
  ben.Act(nf::Op::kJoin, cara);
  Check(Play(all, 6000, [&] { return ben.reply_ok != -1; }) && ben.reply_ok == 1 && ben.reply_vip == cara.vip,
        "and the join gives that room");

  // The same join, then the host list: the friend waiting alone comes before three rooms with company. Ben
  // gets the hub's answer through the spoke, Fay is the hub's own.
  {
    OtherRooms on_spoke, on_hub;
    Check(on_spoke.Open(spoke_port, 0x3000, master_secret, all), "other rooms on the spoke");
    Check(on_hub.Open(hub_port, 0x4000, master_secret, all), "other rooms on the hub");
    Check(JoinThenList(ben, cara, all) && ben.list[0] == cara.vip && on_spoke.IsActive(ben.list[1]),
          "through the linked relay the joined friend's room is first");
    Player fay("Fay", 6, 0x1006);
    all.push_back(&fay);
    Check(ProveThenJoin(fay, hub_port, false, master_secret, all), "Fay on the hub");
    fay.friends = {anna.id};
    anna.friends.push_back(fay.id);
    Check(Play(all, 9000, [&] { return (fay.Flags(anna) & nf::kRoomOpen) != 0; }), "Anna's room is open to Fay");
    Check(JoinThenList(fay, anna, all) && fay.list[0] == anna.vip && on_hub.IsActive(fay.list[1]),
          "on the main relay the joined friend's room is first");
    anna.friends.pop_back();
    all.erase(std::find(all.begin(), all.end(), &fay));
    on_spoke.Close(all);
    on_hub.Close(all);
  }

  // A player without a proven name is still among the recent players of its room on the spoke.
  Player gus("Gus", 9, 0x1009);
  gus.Join(spoke_port, false);
  all.push_back(&gus);
  Check(Play(all, 4000, [&] { return gus.vip != 0; }), "Gus joins the spoke without proving a name");
  gus.talks = {&cara};
  cara.talks = {&gus};
  nf::Id gus_id{};
  const std::string stand_in = "guestGus";
  crypto_blake2b(gus_id.data(), gus_id.size(), reinterpret_cast<const uint8_t*>(stand_in.data()), stand_in.size());
  Check(Play(all, 9000,
             [&] {
               const auto it = cara.state.find(gus_id);
               return it != cara.state.end() && it->second.flags == (nf::kInMyRoom | nf::kGuest);
             }),
        "a guest of the room is listed");
  Check(!anna.state.count(gus_id), "and only for that room");
  all.pop_back();
  cara.talks.clear();

  nf::ProfileBody mine{};
  mine.seq = 1;
  std::snprintf(mine.about, sizeof(mine.about), "Night racer");
  anna.Message(nf::kProfile, &mine, sizeof(mine));
  nf::ProfileGetBody ask{};
  ask.seq = 1;
  std::memcpy(ask.id, anna.id.data(), 32);
  Play(all, 500, [] { return false; });
  ben.unanswered = [&ben, ask, &anna, mine] {
    if (ben.have_card && ben.card.known && std::string(ben.card.about) == "Night racer") return false;
    anna.Message(nf::kProfile, &mine, sizeof(mine));
    ben.Message(nf::kProfileGet, &ask, sizeof(ask));
    return true;
  };
  ben.unanswered();
  Check(Play(all, 12000, [&] { return ben.have_card && std::string(ben.card.about) == "Night racer"; }) && ben.card.known &&
            std::string(ben.card.about) == "Night racer",
        "a friend's card is read across the link");

  // A code typed on one relay finds its player on the other.
  // Dan played on the hub first and left without a word, so the hub still has that connection.
  Player dan_before("Dan", 4, 0x1005);
  all.push_back(&dan_before);
  Check(Arrive(dan_before, hub_port, false, master_secret, all), "Dan on the hub");
  Play(all, 3000, [] { return false; });
  all.pop_back();
  Check(Arrive(dan, spoke_port, false, master_secret, all), "Dan on the spoke");
  dan.codes = {anna.code};
  Check(Play(all, 9000, [&] { return (dan.Flags(anna) & nf::kFromCode) != 0; }), "a friend code crosses");
  dan.codes.clear();
  dan.friends = {cara.id};
  cara.friends.push_back(dan.id);
  Check(Play(all, 9000, [&] { return (dan.Flags(cara) & nf::kRoomOpen) != 0; }),
        "a player who moved to the spoke is served as one of the spoke");
  dan.Act(nf::Op::kJoin, cara);
  Check(Play(all, 6000, [&] { return dan.reply_ok != -1; }) && dan.reply_ok == 1 && dan.reply_vip == cara.vip,
        "and joins there");

  ben.blocked = {anna.id};
  Check(Play(all, 9000, [&] { return (anna.Flags(ben) & nf::kOnline) == 0; }), "blocked across the link");
  ben.blocked.clear();
  Check(Play(all, 9000, [&] { return (anna.Flags(ben) & here) == here; }), "and back");

  Check(!linked(odd_port, "spoke-up"), "the relay with another key never links");

  // A player of the spoke who stops playing goes offline.
  Check((cara.Flags(dan) & here) == here, "Dan is online for Cara");
  all.erase(std::find(all.begin(), all.end(), &dan));
  Check(Play(all, 45000, [&] { return (cara.Flags(dan) & nf::kOnline) == 0; }), "and offline after leaving");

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

#ifndef _WIN32
  kill(again.process, SIGUSR1);
  Check(Play(all, 14000, [&] { return linked(spoke_port, "spoke-down"); }) && again.WaitExit(0) == -999,
        "a draining hub goes quiet on the link while it still serves its players");
#endif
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

// A hub alone, spoken to by the test.
// The test in the place of the hub: it answers the spoke and counts the messages the spoke passes on.
struct FakeHub {
  rl::End end;
  socket_t sock = INVALID_SOCKET;
  std::map<nf::Id, int> actions;  // passed on, by player
  std::map<nf::Id, int> passed;   // every message passed on, by player

  FakeHub(const rl::Key& key, uint16_t port) : end(key, rl::Role::kHub) {
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    const int buffer = 4 * 1024 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(0x7f000001);
    at.sin_port = htons(port);
    if (bind(sock, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0) std::printf("the fake hub has no port\n");
  }
  ~FakeHub() { LARECOMP_CLOSESOCK(sock); }

  void Receive() {
    while (Waiting(sock)) {
      uint8_t buf[2048];
      sockaddr_in from_addr{};
      socklen_t from_len = sizeof(from_addr);
      const int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                              reinterpret_cast<sockaddr*>(&from_addr), &from_len));
      if (n <= 0) return;
      rl::Kind kind{};
      rl::From from;
      std::vector<uint8_t> body;
      if (!end.Open(buf, static_cast<size_t>(n), FakeSpoke::Now(), kind, body, from)) continue;
      if (kind == rl::Kind::kAlive) {
        const auto out = end.Seal(kMagic, kProtocolVersion, kind, nullptr, 0, FakeSpoke::Now(), from.boot);
        sendto(sock, reinterpret_cast<const char*>(out.data()), static_cast<int>(out.size()), 0,
               reinterpret_cast<sockaddr*>(&from_addr), from_len);
        continue;
      }
      nf::Id id{};
      uint8_t type = 0;
      const uint8_t* data = nullptr;
      size_t len = 0;
      if (kind == rl::Kind::kFromPlayer && from.current && rl::UnpackPlayer(body, true, id, type, data, len)) {
        ++passed[id];
        if (type == nf::kAction) ++actions[id];
      }
    }
  }
};

// One player with many connections, each sending all it may: the spoke passes on one player's share of
// messages, and the others' still get through. Counted at the hub's end of the link, against the time the
// flood took here, so a slow PC changes neither bound.
void SpokeAlone(const fs::path& exe) {
  uint8_t master_secret[64], master_public[32], seed[32];
  std::memset(seed, 42, sizeof(seed));
  crypto_eddsa_key_pair(master_secret, master_public, seed);
  const auto root = fs::temp_directory_path() /
                    ("larecomp_relay_share_" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const uint16_t hub_port = FreePort({});
  const uint16_t spoke_port = FreePort({hub_port});
  fs::create_directories(root / "spoke");
  Write(root / "spoke" / "server.toml",
        "identity_master_key = \"" + ident::ToHex(master_public, 32) +
            "\"\nidentity_master = \"127.0.0.1:1\"\nlink_key_file = \"link.key\"\nlink_hub = \"127.0.0.1:" +
            std::to_string(hub_port) + "\"\n");
  Write(root / "spoke" / "link.key", std::string(64, 'a') + "\n");
  rl::Key key{};
  key.fill(0xaa);
  FakeHub hub(key, hub_port);
  RelayChild spoke;
  Check(spoke.Start(exe, spoke_port, root / "spoke", "spoke alone"), "a spoke starts");

  Player ben("Ben", 2, 0x1002);
  std::vector<std::unique_ptr<Player>> many;
  for (int i = 0; i < 60; ++i) many.push_back(std::make_unique<Player>("Max", 7, 0x3000 + i));
  std::vector<Player*> everyone = {&ben};
  auto play = [&](int ms, const std::function<bool()>& done) {
    return Play(everyone, ms, [&] {
      hub.Receive();
      return done();
    });
  };
  Check(play(12000,
             [&] { return Status(spoke_port).find("\"link\":\"spoke-up\"") != std::string::npos; }),
        "its link comes up");
  Check(Arrive(ben, spoke_port, false, master_secret, everyone), "Ben on it");
  for (auto& m : many) {
    everyone.push_back(m.get());
    Check(Arrive(*m, spoke_port, false, master_secret, everyone), "a connection of the player with many");
  }
  play(500, [] { return false; });

  const nf::Id max_id = many.front()->id;
  const uint8_t junk[8] = {};
  hub.passed.clear();
  hub.actions.clear();
  const auto from = std::chrono::steady_clock::now();
  auto next = from, ask_at = from;
  int asked = 0;
  while (std::chrono::steady_clock::now() - from < std::chrono::seconds(4) || asked < 10) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= next) {
      next = now + std::chrono::milliseconds(50);
      for (auto& m : many) m->Message(nf::kSync, junk, sizeof(junk));
    }
    if (now >= ask_at && asked < 10) {
      ask_at = now + std::chrono::milliseconds(300);
      ben.Act(nf::Op::kInvite, *many.front());
      ben.unanswered = nullptr;  // asked once, so that each question counts once
      ++asked;
    }
    play(5, [] { return false; });
  }
  play(1000, [&] { return hub.actions[ben.id] == asked; });
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
  const int flood = hub.passed[max_id];
  const int share = rl::kMessagesPerPlayer * static_cast<int>(seconds + 2);
  Check(flood >= rl::kMessagesPerPlayer && flood <= share, "one player's connections pass on one player's share");
  Check(hub.actions[ben.id] >= asked - 2, "another player of the spoke is still passed on");
  if (flood > share || hub.actions[ben.id] < asked - 2)
    std::printf("passed %d in %.1f s (share %d), %d of %d questions\n", flood, seconds, share,
                hub.actions[ben.id], asked);

  spoke.Kill();
  std::error_code ec;
  fs::remove_all(root, ec);
}

void HubAlone(const fs::path& exe) {
  uint8_t master_secret[64], master_public[32], seed[32], other_secret[64], other_public[32];
  std::memset(seed, 42, sizeof(seed));
  crypto_eddsa_key_pair(master_secret, master_public, seed);
  std::memset(seed, 43, sizeof(seed));
  crypto_eddsa_key_pair(other_secret, other_public, seed);
  const auto root = fs::temp_directory_path() /
                    ("larecomp_relay_alone_" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const uint16_t lone_port = FreePort({});
  const uint16_t shy_port = FreePort({lone_port});
  const uint16_t typo_port = FreePort({lone_port, shy_port});
  const uint16_t short_port = FreePort({lone_port, shy_port, typo_port});
  const uint16_t keyless_port = FreePort({lone_port, shy_port, typo_port, short_port});
  const std::string common = "identity_master_key = \"" + ident::ToHex(master_public, 32) +
                             "\"\nidentity_master = \"127.0.0.1:1\"\nlink_key_file = \"link.key\"\n";
  const std::string key_text(64, 'a');
  for (const char* name : {"lone", "shy", "typo", "short", "keyless"}) {
    fs::create_directories(root / name);
    Write(root / name / "link.key", key_text + "\n");
  }
  Write(root / "lone" / "server.toml", common);
  Write(root / "shy" / "server.toml", common + "link_from = \"127.0.0.2\"\n");
  Write(root / "typo" / "server.toml", common + "link_hub = \"example:443\"\n");
  Write(root / "short" / "server.toml", common);
  Write(root / "short" / "link.key", "abcd\n");
  Write(root / "keyless" / "server.toml", "link_key_file = \"link.key\"\n");

  RelayChild lone, shy, typo, shortened, keyless;
  Check(lone.Start(exe, lone_port, root / "lone", "lone") && shy.Start(exe, shy_port, root / "shy", "shy") &&
            typo.Start(exe, typo_port, root / "typo", "typo") &&
            shortened.Start(exe, short_port, root / "short", "short") &&
            keyless.Start(exe, keyless_port, root / "keyless", "keyless"),
        "the lone relays start");
  std::vector<Player*> all;
  auto says = [&](uint16_t port, const char* what) {
    return Play(all, 5000, [&] {
      return Status(port).find(std::string("\"link\":\"") + what + "\"") != std::string::npos;
    });
  };
  Check(says(lone_port, "hub-down") && says(shy_port, "hub-down"), "a hub waits for its spoke");
  Check(says(typo_port, "off"), "a link_hub that is no address turns the link off");
  Check(says(short_port, "off"), "so does a key that is too short");
  Check(says(keyless_port, "off"), "a relay without the nick check takes no link");

  rl::Key key{}, wrong{};
  key.fill(0xaa);
  wrong.fill(0xbb);
  FakeSpoke stranger(wrong, lone_port), fake(key, lone_port), elsewhere(key, shy_port);
  stranger.Alive();
  fake.master.assign(master_public, master_public + 32);
  elsewhere.master = stranger.master = fake.master;
  auto greet = [&](FakeSpoke& f) {
    for (int i = 0; i < 40 && f.answers < 2; ++i) {
      f.Alive();
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      f.Receive();
    }
    return f.answers >= 2;
  };
  Check(greet(fake), "the hub answers a spoke with the key");
  Check(!greet(elsewhere), "but not from another address than link_from");

  FakeSpoke other_nicks(key, lone_port), no_key_sent(key, lone_port);
  other_nicks.master.assign(other_public, other_public + 32);
  Check(!greet(other_nicks) && !greet(no_key_sent), "a spoke with another nick server, or none, gets no link");

  Player eve("Eve", 5, 0x2001), fay("Fay", 6, 0x2002), forged("Max", 7, 0x2003), renamed("Zed", 8, 0x2004);
  all = {&eve};
  Check(Arrive(eve, lone_port, false, master_secret, all), "Eve on the lone hub");
  eve.friends = {fay.id, forged.id, renamed.id};
  fay.friends = forged.friends = renamed.friends = {eve.id};
  const ident::Ticket good = fay.TicketFor("Fay", master_secret);
  const ident::Ticket unsigned_by_master = forged.TicketFor("Max", other_secret);
  const ident::Ticket for_another_name = renamed.TicketFor("Zed", master_secret);
  std::error_code ec;
  int64_t turn = 0;
  Play(all, 7000, [&] {
    fake.Receive();
    if (turn++ % 100 == 0) {
      fake.Alive();
      auto speak = [&](Player& p, const std::string& name, const ident::Ticket& t) {
        fake.Member(p, name, &t);
        const std::vector<uint8_t> body = p.SyncBody();
        fake.From(p, nf::kSync, p.Signed(nf::kSync, body.data(), body.size()));
      };
      speak(fay, "Fay", good);
      speak(forged, "Max", unsigned_by_master);
      speak(renamed, "Eve", for_another_name);
    }
    return false;
  });
  Check((eve.Flags(fay) & nf::kOnline) != 0, "a player with the nick server's ticket is online at the hub");
  Check(!eve.state.count(forged.id) || !(eve.Flags(forged) & nf::kOnline),
        "one with a ticket of another signer is not taken");
  Check(!(eve.Flags(renamed) & nf::kOnline), "nor one under a name the ticket does not give");

  fake.replies = 0;
  for (int i = 0; i < 100; ++i) {
    nf::ActionBody a{};
    a.seq = 1000 + static_cast<uint32_t>(i);
    a.op = static_cast<uint8_t>(nf::Op::kInvite);
    std::memcpy(a.id, eve.id.data(), 32);
    fake.From(fay, nf::kAction, fay.Signed(nf::kAction, &a, sizeof(a)));
  }
  Play(all, 1500, [&] {
    fake.Receive();
    return false;
  });
  Check(fake.replies > 0 && fake.replies <= 45, "each player of the spoke has a budget of messages");

  lone.Kill();
  shy.Kill();
  typo.Kill();
  shortened.Kill();
  keyless.Kill();
  auto logged = [&](const char* name, const char* what) {
    std::ifstream in(root / name / "relay.log");
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()).find(what) !=
           std::string::npos;
  };
  Check(logged("keyless", "both relays need identity_master_key"), "and says why");
  Check(logged("lone", "link: refused a player of the other relay"), "a refused ticket is in the log");
  std::ifstream log(root / "lone" / "relay.log");
  const std::string text((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
  Check(text.find("link: refused a packet") != std::string::npos, "a packet with the wrong key is in the log");
  log.close();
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
  // Built twice, so that each program stays well inside the time a test may take.
#ifdef LARECOMP_RELAY_LINK_ALONE
  constexpr bool kAlone = true;
#else
  constexpr bool kAlone = false;
#endif
  if (kAlone) {
    SpokeAlone(exe);
    HubAlone(exe);
  } else {
    Packets();
    JoinHints();
    TwoRelays(exe);
  }
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}

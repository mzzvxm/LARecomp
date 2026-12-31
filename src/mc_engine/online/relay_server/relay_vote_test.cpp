// SPDX-License-Identifier: GPL-3.0-only
// The votes to kick and the owner's kicks and bans of one player, on a real
// relay over loopback UDP. Each fake game has its own 127.0.0.x address and a
// proven identity. No game, no SDK, no outside network.
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_log_capture.h"

namespace fs = std::filesystem;
namespace vk = larecomp::vote;
namespace mk = larecomp::market;
namespace ident = larecomp::identity;

static int g_failures = 0;
static void Check(bool ok, const char* what) {
  if (ok) return;
  ++g_failures;
  std::fprintf(stderr, "FAIL: %s\n", what);
}

static ident::KeyPair Keys(uint8_t n) {
  uint8_t seed[32];
  std::memset(seed, n, sizeof(seed));
  return ident::KeyPairFromSeed(seed);
}

// macOS gives loopback only 127.0.0.1, so there the fake games all share it and
// what tells addresses apart cannot be checked.
static bool g_own_addresses = true;

static bool SecondLoopback() {
  const socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7f000002);
  const bool bound = bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
  LARECOMP_CLOSESOCK(s);
  return bound;
}

struct Game {
  socket_t s = INVALID_SOCKET;
  uint16_t port = 0;
  uint64_t sid = 0;
  std::string nick;
  ident::KeyPair keys{};
  uint32_t vip = 0;
  bool acked = false;
  uint32_t version = 3;
  bool old = false;  // from before the votes
  bool host = false;
  std::map<uint32_t, int> listed;  // host vip -> players, from the last room list
  int64_t list_next = 0;
  uint32_t said = 0;
  int64_t roster_next = 0;
  std::vector<std::string> chat;
  std::map<uint32_t, int> heard;  // sender vip -> game packets
  std::vector<vk::RosterEntry> roster;
  std::vector<vk::AnswerTell> answers;
  std::optional<vk::VoteTell> vote;
  std::vector<vk::NoticeTell> notices;
  std::vector<mk::ListEntry> cars;
  std::vector<mk::AnswerTell> bought;
  std::vector<mk::SoldTell> sold;
  int done_acks = 0;

  Game(uint16_t relay, uint64_t session, const std::string& name, uint8_t key, uint8_t host) {
    port = relay, sid = session, nick = name, keys = Keys(key);
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000000u | host);
    bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    a.sin_addr.s_addr = htonl(0x7f000001);
    a.sin_port = htons(relay);
    connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
  }
  Game(const Game&) = delete;
  ~Game() { if (s != INVALID_SOCKET) LARECOMP_CLOSESOCK(s); }

  template <class T>
  void Send(T msg, uint8_t type) {
    msg.hdr.magic = kMagic, msg.hdr.version = kProtocolVersion, msg.hdr.type = type;
    send(s, reinterpret_cast<const char*>(&msg), sizeof(msg), 0);
  }
  void Beat(bool first = false) {
    RegisterMsg m{};
    m.session.session_id = sid;
    m.session.virtual_ip = vip;
    m.session.max_players = 16;
    m.session.is_host = host;
    m.session.prop_count = 1;
    m.session.props[0] = {0x1C415256u, version};
    std::snprintf(m.session.gamertag, sizeof(m.session.gamertag), "%s", nick.c_str());
    Send(m, static_cast<uint8_t>(first ? MsgType::kRegister : MsgType::kHeartbeat));
    const vk::HereAsk here;
    if (!old) Ask(&here, sizeof(here));
  }
  void Ask(const void* body, size_t len, uint8_t type = vk::kFromGame) {
    uint8_t out[256];
    MsgHeader h{};
    h.magic = kMagic, h.version = kProtocolVersion, h.type = type;
    std::memcpy(out, &h, sizeof(h));
    std::memcpy(out + sizeof(h), body, len);
    send(s, reinterpret_cast<const char*>(out), static_cast<int>(sizeof(h) + len), 0);
  }
  // As often as a wait loop likes: the relay has a limit, so most of the calls send nothing.
  void AskRoster() {
    const int64_t now = NowMs();
    if (now < roster_next && roster_next - now <= 250) return;
    roster_next = now + 250;
    const vk::RosterAsk ask;
    Ask(&ask, sizeof(ask));
  }
  void Say(const std::string& text) {
    uint8_t out[sizeof(larecomp::chat::SendBody) + 32] = {};
    const larecomp::chat::SendBody body{++said, static_cast<uint16_t>(text.size())};
    std::memcpy(out, &body, sizeof(body));
    std::memcpy(out + sizeof(body), text.data(), text.size());
    Ask(out, sizeof(body) + text.size(), larecomp::chat::kChatSend);
  }
  // The relay answers only a few list requests a second.
  void AskList() {
    const int64_t now = NowMs();
    if (now < list_next) return;
    list_next = now + 300;
    Send(QueryMsg{}, static_cast<uint8_t>(MsgType::kQuery));
  }
  bool Got(const std::string& text) const {
    return std::any_of(chat.begin(), chat.end(), [&](const auto& line) { return line.find(text) != std::string::npos; });
  }
  void Start(uint32_t target, uint32_t nonce) {
    vk::StartAsk a;
    a.nonce = nonce, a.target_vip = target;
    Ask(&a, sizeof(a));
  }
  void Cast(uint32_t id, bool yes) {
    vk::CastAsk a;
    a.vote = id, a.yes = yes;
    Ask(&a, sizeof(a));
  }
  void Play(uint32_t to, uint16_t at_port = 3074) {
    uint8_t out[sizeof(RelayMsg) + 4] = {};
    RelayMsg m{};
    m.hdr.magic = kMagic, m.hdr.version = kProtocolVersion;
    m.hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    m.addr = to, m.src_port = at_port, m.inner_len = 4;
    std::memcpy(out, &m, sizeof(m));
    send(s, reinterpret_cast<const char*>(out), sizeof(out), 0);
  }
  void Prove(const ident::ChallengeMsg& c) {
    ident::ProofMsg p{};
    std::memcpy(p.nonce, c.nonce, sizeof(p.nonce));
    std::snprintf(p.relay, sizeof(p.relay), "%s", ident::CanonicalRelayName("127.0.0.1", port).c_str());
    auto& b = p.ticket.body;
    b.version = ident::kTicketVersion;
    std::snprintf(b.nick, sizeof(b.nick), "%s", nick.c_str());
    std::memcpy(b.pubkey, keys.pub, 32);
    b.nick_len = static_cast<uint8_t>(nick.size());
    b.expires = static_cast<decltype(b.expires)>(ident::NowUnix() + 3600);
    ident::Sign(p.ticket.sig, Keys(200), ident::TicketMessage(b));
    ident::Sign(p.sig, keys, ident::ProofMessage(p.nonce, p.relay, p.ticket));
    Send(p, ident::kProof);
  }
  void Read() {
    for (;;) {
      fd_set rd;
      FD_ZERO(&rd);
      FD_SET(s, &rd);
      timeval none{};
      if (select(static_cast<int>(s) + 1, &rd, nullptr, nullptr, &none) <= 0) return;
      uint8_t buf[2048];
      const int n = recv(s, reinterpret_cast<char*>(buf), sizeof(buf), 0);
      if (n < static_cast<int>(sizeof(MsgHeader))) return;
      MsgHeader h;
      std::memcpy(&h, buf, sizeof(h));
      const uint8_t* body = buf + sizeof(h);
      const size_t len = static_cast<size_t>(n) - sizeof(h);
      if (h.type == static_cast<uint8_t>(MsgType::kPing)) {
        PingMsg p;
        std::memcpy(&p, buf, sizeof(p));
        Send(p, static_cast<uint8_t>(MsgType::kPong));
      } else if (h.type == static_cast<uint8_t>(MsgType::kRegisterAck)) {
        RegisterMsg r;
        std::memcpy(&r, buf, sizeof(r));
        vip = r.session.virtual_ip, acked = true;
      } else if (h.type == static_cast<uint8_t>(MsgType::kList) && n >= static_cast<int>(sizeof(ListMsg))) {
        ListMsg list;
        std::memcpy(&list, buf, sizeof(list));
        listed.clear();
        for (int i = 0; i < list.count && sizeof(ListMsg) + (i + 1) * sizeof(SessionInfo) <= static_cast<size_t>(n); ++i) {
          SessionInfo info;
          std::memcpy(&info, buf + sizeof(ListMsg) + i * sizeof(SessionInfo), sizeof(info));
          listed[info.virtual_ip] = info.cur_players;
        }
      } else if (h.type == static_cast<uint8_t>(MsgType::kRelayDeliver)) {
        RelayMsg r;
        std::memcpy(&r, buf, sizeof(r));
        ++heard[r.addr];
      } else if (h.type == ident::kChallenge) {
        ident::ChallengeMsg c;
        std::memcpy(&c, buf, sizeof(c));
        Prove(c);
      } else if (h.type == larecomp::chat::kChatDeliver && len >= sizeof(larecomp::chat::DeliverBody)) {
        larecomp::chat::DeliverBody line;
        std::memcpy(&line, body, sizeof(line));
        chat.push_back(std::string(line.name) + ": " +
                       std::string(reinterpret_cast<const char*>(body) + sizeof(line), len - sizeof(line)));
        const larecomp::chat::AckBody ack{line.id};
        Ask(&ack, sizeof(ack), larecomp::chat::kChatDeliverAck);
      } else if (h.type == vk::kFromRelay && len && !old) {
        vk::AnswerTell a;
        vk::VoteTell v;
        vk::NoticeTell t;
        mk::AnswerTell ma;
        mk::DoneAckTell md;
        mk::SoldTell ms;
        if (body[0] == uint8_t(mk::Tell::kAnswer) && vk::Read(body, len, ma)) bought.push_back(ma);
        if (body[0] == uint8_t(mk::Tell::kDoneAck) && vk::Read(body, len, md)) ++done_acks;
        if (body[0] == uint8_t(mk::Tell::kSold) && vk::Read(body, len, ms)) sold.push_back(ms);
        if (body[0] == uint8_t(mk::Tell::kList) && len == sizeof(mk::ListHead) + body[1] * sizeof(mk::ListEntry)) {
          cars.assign(body[1], {});
          if (body[1]) std::memcpy(cars.data(), body + sizeof(mk::ListHead), body[1] * sizeof(mk::ListEntry));
        }
        if (body[0] == uint8_t(vk::Tell::kAnswer) && vk::Read(body, len, a)) answers.push_back(a);
        if (body[0] == uint8_t(vk::Tell::kVote) && vk::Read(body, len, v)) vote = v;
        if (body[0] == uint8_t(vk::Tell::kNotice) && vk::Read(body, len, t)) notices.push_back(t);
        if (body[0] == uint8_t(vk::Tell::kRoster) && len >= sizeof(vk::RosterHead)) {
          roster.assign(body[1], {});
          if (len == sizeof(vk::RosterHead) + roster.size() * sizeof(vk::RosterEntry))
            std::memcpy(roster.data(), body + sizeof(vk::RosterHead), roster.size() * sizeof(vk::RosterEntry));
          else
            roster.clear();
        }
      }
    }
  }
  bool Told(vk::Reason reason) const {
    return std::any_of(notices.begin(), notices.end(), [&](const auto& n) { return n.reason == uint8_t(reason); });
  }
};

using Games = std::vector<Game*>;

// Everybody in `room` trades game data; everybody in `all` reads.
template <class F>
static bool Until(const Games& all, const Games& room, F&& done, int timeout_ms = 3000) {
  const int64_t end = NowMs() + timeout_ms;
  int64_t beat = 0;
  while (NowMs() < end) {
    if (NowMs() >= beat) {
      beat = NowMs() + 200;
      for (Game* g : all) {
        g->Send(ident::HelloMsg{}, ident::kHello);  // the proof lapses as the clock is moved
        g->Beat();
      }
    }
    for (Game* a : room)
      for (Game* b : room)
        if (a != b && a->vip && b->vip) a->Play(b->vip);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    for (Game* g : all) g->Read();
    if (done()) return true;
  }
  return false;
}

static bool Join(Game& g) {
  ident::HelloMsg h{};
  g.Send(h, ident::kHello);
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  g.Read();
  g.Beat(true);
  return Until({&g}, {}, [&] { return g.acked; });
}

static std::string Http(uint16_t port, const std::string& method, const std::string& path) {
  const socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(0x7f000001);
  std::string out;
  if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) {
    const std::string host = "localhost:" + std::to_string(port);
    const std::string req = method + " " + path + (path.find('?') == std::string::npos ? "?" : "&") + "key=" + g_token +
                            " HTTP/1.1\r\nHost: " + host + "\r\nOrigin: http://" + host + "\r\nContent-Length: 0\r\n\r\n";
    const auto end = http::Clock::now() + std::chrono::seconds(3);
    http::Send(s, req.data(), req.size(), end);
    char buf[4096];
    while (http::Ready(s, false, end)) {
      const int n = recv(s, buf, sizeof(buf), 0);
      if (n <= 0) break;
      out.append(buf, static_cast<size_t>(n));
    }
  }
  LARECOMP_CLOSESOCK(s);
  return out;
}

static std::string Hex(uint64_t v) {
  char b[24];
  std::snprintf(b, sizeof(b), "%016llX", static_cast<unsigned long long>(v));
  return b;
}

static std::string File(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The room list's count and the room's chat are for those who stayed: a game whose join the host turns down
// trades game data with it for a moment only.
static void Together(uint16_t port) {
  g_test_together_ms.store(1500);
  Game h(port, 0x3A1, "Hal", 71, 71), m(port, 0x3B1, "Mia", 72, 72), j(port, 0x3C1, "Jon", 73, 73);
  h.host = true;
  const Games all{&h, &m, &j}, room{&h, &m};
  bool joined = true;
  for (Game* g : all) joined &= Join(*g);
  Check(joined, "a host and two players join the server");
  if (!joined) return;
  Check(Until(all, room, [&] { j.AskList(); return j.listed[h.vip] == 2; }, 6000), "a player who stays is counted");
  // Turned down: data both ways for a moment, then only the joiner goes on sending for a while.
  for (int i = 0; i < 4; ++i) {
    j.Play(h.vip), h.Play(j.vip);
    Until(all, room, [&] { return false; }, 60);
  }
  j.Say("failed join");
  const int64_t until = NowMs() + 2200;
  int64_t next = 0;
  Until(all, room, [&] {
    if (NowMs() >= next) next = NowMs() + 100, j.Play(h.vip);
    return NowMs() >= until;
  }, 4000);
  for (Game* g : all) g->chat.clear();
  j.listed.clear();
  h.Say("only the room");
  Until(all, room, [&] { j.Play(h.vip); j.AskList(); return m.Got("only the room") && !j.listed.empty(); });
  Until(all, room, [&] { j.Play(h.vip); return false; }, 300);
  Check(h.Got("only the room") && m.Got("only the room"), "the room hears its own lines");
  Check(!j.Got("only the room"), "one who was turned down does not");
  Check(j.listed[h.vip] == 2, "and is not counted");
  // The same game gets in: both sides go on trading.
  const Games three{&h, &m, &j};
  Check(Until(all, three, [&] { j.AskList(); return j.listed[h.vip] == 3; }, 8000), "once it stays it is counted");
  h.Say("welcome");
  Check(Until(all, three, [&] { return j.Got("welcome"); }), "and hears the room");
  Check(!h.Got("failed join"), "a later join cannot deliver a line from the first attempt");
  g_test_together_ms.store(0);
}

static void Greetings(uint16_t port) {
  g_test_together_ms.store(kTogetherMs);
  g_test_link_ttl_ms.store(kLinkTtlMs);
  Game host(port, 0x501, "Host", 81, 81), guest(port, 0x502, "Guest", 82, 82);
  const Games room{&host, &guest};
  Check(Join(host) && Join(guest), "two players join for chat");
  Until(room, room, [] { return false; }, 400);
  guest.Say("hello");
  host.Say("welcome");
  Until(room, room, [] { return false; }, 7600);
  guest.Say("[car guard] notice");
  Until(room, room, [] { return false; }, 500);
  Check(guest.Got("hello") && guest.Got("notice") && host.Got("welcome"), "immediate echoes");
  Check(!host.Got("hello") && !guest.Got("welcome") && !host.Got("notice"), "early lines wait");
  Check(Until(room, room, [&] { return host.Got("hello") && guest.Got("welcome") && host.Got("notice"); }, 5000),
        "the ten-second room receives both greetings and the automatic notice");
  g_test_together_ms.store(0);
  g_test_link_ttl_ms.store(1500);
}

static void Votes(uint16_t port) {
  Game a(port, 0xA1, "Ana", 1, 11), b(port, 0xB1, "Bob", 2, 12), c(port, 0xC1, "Cid", 3, 13), d(port, 0xD1, "Dan", 4, 14);
  Game x(port, 0xE1, "Eve", 5, 15), y(port, 0xF1, "Fay", 6, 14);
  const Games all{&a, &b, &c, &d, &x, &y}, room{&a, &b, &c, &d};
  bool joined = true;
  for (Game* g : all) joined &= Join(*g);
  Check(joined, "six games join");
  if (!joined) return;

  Check(Until(all, room, [&] { a.AskRoster(); return a.roster.size() == 4; }), "the list has the room only");
  // One that only knocks: game data both ways for a moment, then it is still in reach of the room.
  for (int i = 0; i < 5; ++i) {
    x.Play(a.vip), a.Play(x.vip);
    Until(all, room, [&] { return false; }, 60);
  }
  a.roster.clear();
  Until(all, room, [&] { a.AskRoster(); return !a.roster.empty(); });
  Check(a.heard.count(x.vip) && a.roster.size() == 4, "who only knocks is not of the room");
  a.answers.clear();
  a.Start(x.vip, 3);
  Until(all, room, [&] { return !a.answers.empty(); });
  Check(!a.answers.empty() && a.answers[0].answer == uint8_t(vk::Answer::kGone), "and cannot be voted on");
  a.answers.clear();
  int you = 0;
  for (const auto& e : a.roster) you += (e.flags & vk::kRosterYou) && e.vip == a.vip;
  Check(you == 1, "and says which one is me");

  Until(all, {&x, &y}, [&] { x.AskRoster(); return x.roster.size() == 2; });
  x.Start(y.vip, 1);
  Until(all, {&x, &y}, [&] { return !x.answers.empty(); });
  Check(!x.answers.empty() && x.answers[0].answer == uint8_t(vk::Answer::kTooFew), "two players cannot vote");
  x.answers.clear();
  x.Start(a.vip, 2);
  Until(all, room, [&] { return !x.answers.empty(); });
  Check(!x.answers.empty() && x.answers[0].answer == uint8_t(vk::Answer::kGone), "no vote against another room");

  a.Start(d.vip, 7);
  Check(Until(all, room, [&] { return a.vote && b.vote && c.vote && d.vote; }), "the whole room sees the vote");
  Check(a.answers.size() == 1 && a.answers[0].nonce == 7 && a.answers[0].answer == 0, "the caller is answered");
  Check(!x.vote && !y.vote, "another room does not see it");
  Check(a.vote && a.vote->role == uint8_t(vk::Role::kSaidYes) && a.vote->yes == 1 && a.vote->needed == 2 &&
            vk::CleanName(a.vote->target) == "Dan" && vk::CleanName(a.vote->caller) == "Ana", "with names and counts");
  Check(d.vote && d.vote->role == uint8_t(vk::Role::kTarget), "the target knows it is them");
  const uint32_t id = a.vote ? a.vote->vote : 0;
  d.Cast(id, false);
  x.Cast(id, true);
  Until(all, room, [&] { return false; }, 300);
  Check(a.vote && a.vote->yes == 1 && a.vote->no == 0, "neither the target nor a stranger counts");
  // Somebody of another room knocks just as it passes, long enough after the first time for that to be forgotten.
  Until(all, room, [&] { return false; }, 2000);
  for (int i = 0; i < 3; ++i) {
    x.Play(a.vip), a.Play(x.vip);
    Until(all, {&a, &b, &c, &d}, [&] { return false; }, 60);
  }
  b.Cast(id, true);
  Check(Until(all, room, [&] { return a.vote->phase == uint8_t(vk::Phase::kPassed) && d.Told(vk::Reason::kVotedOut); }),
        "more than half passes it and the target is told to leave");
  Check(!a.Told(vk::Reason::kVotedOut), "nobody else is");

  Until(all, room, [&] { return false; }, 5500);
  Until(all, room, [&] { return false; }, 600);
  for (Game* g : all) g->heard.clear();
  Until(all, room, [&] { return false; }, 700);
  Check(d.heard.empty() && !a.heard.count(d.vip) && !b.heard.count(d.vip), "the target and the room no longer hear each other");
  Check(a.heard.count(b.vip) && b.heard.count(c.vip), "the room plays on");
  Check(d.Told(vk::Reason::kKeptOut), "the target is told it is kept out");
  Check(!y.Told(vk::Reason::kVotedOut) && !y.Told(vk::Reason::kKeptOut),
        "the other player already online at that address receives neither notice");
  a.heard.clear();
  d.Play(0, kDiscoveryPort);
  x.Play(0, kDiscoveryPort);
  const Games remaining{&a, &b, &c};
  Until(all, remaining, [&] { return a.heard.count(x.vip) != 0; });
  if (g_own_addresses)
    Check(a.heard.count(x.vip) && !a.heard.count(d.vip), "nor does its search for rooms reach them");
  // Keep the first room playing while the other one settles.
  Check(Until(all, {&d, &x, &y}, [&] {
    for (Game* from : remaining)
      for (Game* to : remaining)
        if (from != to) from->Play(to->vip);
    d.AskRoster();
    return d.roster.size() == 3;
  }), "another room takes it in");

  // The same person with a new game and another address.
  Game again(port, 0xD2, "Dan", 4, 24);
  Check(Join(again), "a restarted game joins the server");
  Games more = all;
  more.push_back(&again);
  a.heard.clear();
  Until(more, {&a, &b, &c, &again}, [&] { return false; }, 600);
  Check(!a.heard.count(again.vip) && again.heard.empty(), "but not the room");

  a.roster.clear();
  Until(more, {&a, &b, &c}, [&] { a.AskRoster(); return a.roster.size() == 3; });
  a.answers.clear();
  a.Start(c.vip, 8);
  Until(more, {&a, &b, &c}, [&] { return !a.answers.empty(); });
  Check(!a.answers.empty() && a.answers[0].answer == uint8_t(vk::Answer::kCallerWait) && a.answers[0].wait_sec > 60,
        "the caller waits before the next one");

  g_test_now_offset_ms.fetch_add(15 * 60'000);
  for (Game* g : more) g->acked = false, g->heard.clear();
  Check(Until(more, {&a, &b, &c, &d}, [&] { return a.heard.count(d.vip) && d.heard.count(a.vip); }, 6000),
        "after fifteen minutes it may come back");
}

// A car sold inside a room: the relay judges, the buyer's game finishes, the seller is paid once.
static void Market(uint16_t port) {
  Game a(port, 0x4A1, "Sal", 91, 91), b(port, 0x4B1, "Bea", 92, 92), x(port, 0x4C1, "Xan", 93, 93);
  const Games all{&a, &b, &x}, room{&a, &b};
  Check(Join(a) && Join(b) && Join(x), "three join for the market");
  Check(Until(all, room, [&] { a.AskRoster(); return a.roster.size() == 2; }, 6000), "a room of two");
  auto offer = [&](uint64_t car) {
    mk::OfferAsk o;
    o.policy = uint8_t(mk::Policy::kEveryone), o.car = car, o.vehicle = 3;
    a.Ask(&o, sizeof(o));
  };
  auto buy = [&](Game& g, uint32_t nonce, uint64_t car) {
    mk::BuyAsk q;
    q.nonce = nonce, q.seller_vip = a.vip, q.car = car;
    g.bought.clear();
    int64_t again = 0;  // asked until answered, as the game does
    return Until(all, room, [&] {
      if (NowMs() >= again) { again = NowMs() + 500; g.Ask(&q, sizeof(q)); }
      return !g.bought.empty();
    }) ? g.bought.back() : mk::AnswerTell{};
  };
  offer(0x1234);
  int64_t next = 0;
  Check(Until(all, room, [&] {
    if (NowMs() >= next) { next = NowMs() + 200; const mk::ListAsk q; b.Ask(&q, sizeof(q)); x.Ask(&q, sizeof(q)); }
    return b.cars.size() == 1;
  }), "the room sees the car");
  Check(b.cars.size() == 1 && b.cars[0].vip == a.vip && b.cars[0].car == 0x1234 && b.cars[0].vehicle == 3, "that car");
  Check(x.cars.empty(), "another room does not");
  Check(buy(x, 1, 0x1234).answer == uint8_t(mk::Answer::kGone), "nor buys it");
  Check(buy(b, 1, 0x9999).answer == uint8_t(mk::Answer::kChanged), "a car the seller left is refused");
  const auto ok = buy(b, 2, 0x1234);
  Check(ok.answer == uint8_t(mk::Answer::kApproved) && ok.sale, "the sale is approved");
  Until(all, room, [] { return false; }, 300);
  Check(a.sold.empty(), "the seller waits for the buyer's game");
  mk::DoneAsk done;
  done.sale = ok.sale, done.bought = 1;
  x.Ask(&done, sizeof(done));
  Until(all, room, [] { return false; }, 300);
  Check(a.sold.empty() && !x.done_acks, "a stranger cannot finish it");
  b.Ask(&done, sizeof(done));
  Check(Until(all, room, [&] { return b.done_acks && !a.sold.empty(); }, 6000), "then the seller is told");
  Check(!a.sold.empty() && a.sold[0].sale == ok.sale && vk::CleanName(a.sold[0].buyer) == "Bea", "who bought it");
  mk::PaidAsk paid;
  paid.sale = ok.sale;
  a.Ask(&paid, sizeof(paid));
  Until(all, room, [] { return false; }, 300);
  a.sold.clear();
  Until(all, room, [] { return false; }, 2600);
  Check(a.sold.empty(), "and not again once paid");
}

static void OldGames(uint16_t port) {
  Game a(port, 0x2A1, "Lea", 51, 51), b(port, 0x2B1, "Max", 52, 52), c(port, 0x2C1, "Ned", 53, 53), d(port, 0x2D1, "Oda", 54, 54);
  c.old = d.old = true;
  const Games all{&a, &b, &c, &d};
  bool joined = true;
  for (Game* g : all) joined &= Join(*g);
  Check(joined, "four games join, two of them old");
  if (!joined) return;
  const Games few{&a, &c, &d};
  Check(Until(all, few, [&] { a.AskRoster(); return a.roster.size() == 3; }), "old games are listed");
  a.Start(d.vip, 1);
  Until(all, few, [&] { return !a.answers.empty(); });
  Check(!a.answers.empty() && a.answers[0].answer == uint8_t(vk::Answer::kNoVoters), "one player alone among old games calls no vote");
  Check(Until(all, all, [&] { a.AskRoster(); return a.roster.size() == 4; }), "another new game comes in");
  a.Start(d.vip, 2);
  Check(Until(all, all, [&] { return b.vote.has_value(); }) && b.vote->eligible == 2 && b.vote->needed == 2,
        "the old game is not counted");
  if (!b.vote) return;
  Check(Until(all, all, [&] { return !d.chat.empty(); }) && d.chat[0] == "SERVER: Lea called a vote to kick you from this room.",
        "an old game reads in the chat that a vote is about it");
  b.Cast(b.vote->vote, true);
  Check(Until(all, all, [&] { return d.chat.size() == 2; }) &&
            d.chat[1] == "SERVER: The room voted to kick you. You can come back in 15 minutes.",
        "and that it was voted out");
  Check(a.chat.empty() && b.chat.empty() && c.chat.empty(), "nobody else gets those lines");
}

static void Owner(uint16_t port, const fs::path& data) {
  const uint16_t http = static_cast<uint16_t>(port + 1);
  Game a(port, 0x1A1, "Gus01", 31, 31), b(port, 0x1B1, "Hal", 32, 31);  // one house, two players
  const bool joined = Join(a) && Join(b);
  Check(joined, "two games behind one address join");
  if (!joined) return;
  Check(Until({&a, &b}, {}, [&] { return Http(http, "GET", "/api/state").find("\"verified\":true") != std::string::npos; }),
        "the panel knows a proven player");
  Check(Http(http, "GET", "/api/kick?sid=" + Hex(a.sid)).find(" 405 ") != std::string::npos, "a kick is a POST");
  Check(Http(http, "POST", "/api/kick?sid=zz").find(" 400 ") != std::string::npos &&
            Http(http, "POST", "/api/kick?sid=" + Hex(a.sid) + "&min=0").find(" 400 ") != std::string::npos,
        "a bad player or time is refused");
  Check(Http(http, "POST", "/api/kick?sid=" + Hex(a.sid) + "&min=10").find(" 200 ") != std::string::npos, "kick one player");
  Check(Until({&a, &b}, {}, [&] { return a.Told(vk::Reason::kRelayKick); }), "it is told");
  Check(!a.notices.empty() && a.notices.back().left_sec > 500 && a.notices.back().left_sec <= 600, "and for how long");
  Check(Until({&a, &b}, {}, [&] { return Http(http, "GET", "/api/state").find("\"nick\":\"Gus01\"") != std::string::npos; }),
        "the panel shows the name as typed");
  auto alone = [&](Game& in, Game& out) {
    Until({&in, &out}, {}, [&] { return false; }, 400);
    in.heard.clear(), out.heard.clear();
    Until({&in, &out}, {&in, &out}, [&] { return false; }, 500);
    return in.heard.empty() && out.heard.empty();
  };
  Check(alone(b, a), "it is off the server and its heartbeats do not bring it back");
  Check(!b.Told(vk::Reason::kRelayKick), "the other player of the address stays");
  g_test_now_offset_ms.fetch_add(9 * 60'000);
  Check(alone(b, a), "still off a minute before the end");
  g_test_now_offset_ms.fetch_add(61'000);
  Check(Until({&a, &b}, {&a, &b}, [&] { return a.heard.count(b.vip) != 0; }, 6000), "and back by itself after it");

  Game c(port, 0x1C1, "Ivy", 33, 33), d(port, 0x1D1, "Joe", 34, 34);
  Check(Join(c) && Join(d), "two more join");
  Check(Http(http, "POST", "/api/ban?sid=" + Hex(c.sid)).find(" 200 ") != std::string::npos, "ban one player");
  Check(Until({&c, &d}, {}, [&] { return c.Told(vk::Reason::kRelayBan); }) && alone(d, c), "it is told and gone");
  Check(Until({&d}, {}, [&] { return File(data / "relay_bans.txt").find("player ") == 0; }), "the ban is on disk");
  {
    std::unordered_set<uint32_t> ips;
    std::vector<PlayerBan> players;
    Check(LoadBansFile((data / "relay_bans.txt").string(), ips, &players) && ips.empty() && players.size() == 1 &&
              players[0].nick == "Ivy" && players[0].has_key && players[0].AddressLeftMs() > 6 * 24 * 3600'000ll &&
              players[0].AddressLeftMs() <= 7 * 24 * 3600'000ll && std::equal(players[0].key.begin(), players[0].key.end(), c.keys.pub),
          "and reads back");
  }
  Game moved(port, 0x1C2, "Ivy", 33, 43), renamed(port, 0x1C3, "Ken", 35, 33);
  Join(moved);
  const bool moved_out = moved.Told(vk::Reason::kRelayBan) && alone(d, moved);
  if (g_own_addresses) Check(moved_out, "another address does not get around it");
  Join(renamed);
  Check(renamed.Told(vk::Reason::kRelayBan) && !renamed.acked, "nor does a new identity on the same address");
  Check(!renamed.notices.empty() && renamed.notices.back().left_sec > 6 * 24 * 3600 && !moved.notices.empty() &&
            moved.notices.back().left_sec == 0,
        "which reads when that ends, as the player does not");
  g_test_now_offset_ms.fetch_add(7ll * 24 * 3600'000);
  moved.notices.clear();
  Check(Join(renamed), "a week later the address is free");
  Check(alone(d, moved) && moved.Told(vk::Reason::kRelayBan), "and the player is still out");
  const std::string state = Http(http, "GET", "/api/state");
  const size_t at = state.find("\"sent_away\":[{\"id\":");
  Check(at != std::string::npos && state.find("\"nick\":\"Ivy\"", at) != std::string::npos, "the panel lists it");
  if (at != std::string::npos) {
    const std::string id = std::to_string(std::strtoul(state.c_str() + at + 19, nullptr, 10));
    Check(Http(http, "POST", "/api/unban?id=" + id).find(" 200 ") != std::string::npos, "lift it");
  }
  Check(Until({&c, &d}, {&c, &d}, [&] { return c.heard.count(d.vip) != 0; }, 6000), "and it is back");
  Check(File(data / "relay_bans.txt").find("player ") == std::string::npos, "the file forgets it");

  // Without a proven identity there is only the address to ban, and it ends.
  {
    std::unordered_set<uint32_t> ips;
    std::vector<PlayerBan> players(1), back;
    players[0].ip_net = htonl(0xCB007107);
    players[0].ip_until = WallSec() + 60;
    players[0].nick = "No Key";
    const std::string path = (data / "keyless.txt").string();
    Check(SaveBansFile(path, ips, players) && LoadBansFile(path, ips, &back) && back.size() == 1 && !back[0].has_key &&
              back[0].nick == "No Key" && back[0].ip_net == players[0].ip_net && !back[0].Over(),
          "a ban without an identity reads back");
    g_test_now_offset_ms.fetch_add(61'000);
    Check(back[0].Over(), "and is over with its address");
  }

  if (g_own_addresses) {
    // The address ban from before still works, and now says so.
    Check(Http(http, "POST", "/api/ban?ip=127.0.0.34").find(" 200 ") != std::string::npos, "ban an address");
    d.notices.clear();
    Check(Until({&c, &d}, {}, [&] { return d.Told(vk::Reason::kRelayBan); }) && alone(c, d), "its player is told and gone");
    Http(http, "POST", "/api/unban?ip=127.0.0.34");
    Check(Until({&c, &d}, {&c, &d}, [&] { return c.heard.count(d.vip) != 0; }, 6000), "until it is lifted");
  }
}

static void OpenRooms(uint16_t port) {
  std::vector<std::unique_ptr<Game>> games;
  for (int i = 0; i < 100; ++i) {
    games.emplace_back(new Game(port, 5000+i, "Driver"+std::to_string(i), 1+i, 1+i));
    if (!Join(*games.back())) {
      Check(false, "100 players register");
      return;
    }
  }
  auto play = [&] {
    for (int i = 0; i < 100; ++i) {
      auto& g = games[i];
      g->Read();
      auto& host = games[i/25*25];
      if (g != host) g->Play(host->vip), host->Play(g->vip);
    }
  };
  for (int i = 0; i < 20; ++i) {
    play();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  int replies = 0;
  const auto start = NowMs();
  const auto refresh = g_test_recompute_count.load();
  for (int round = 0; round < 5; ++round) {
    for (auto& g : games) {
      g->roster.clear();
      g->Beat();
      g->AskRoster();
    }
    for (int i = 0; i < 10; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      play();
    }
    for (auto& g : games) replies += g->roster.size() == 25;
  }
  std::fprintf(stderr, "%d/500 complete rosters, %lld ms, %lld refreshes\n", replies,
               (long long)(NowMs()-start), (long long)(g_test_recompute_count.load()-refresh));
  Check(replies == 500, "four independent rooms of 25");
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  const fs::path root = fs::temp_directory_path() /
      ("larecomp_relay_vote_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "data");
  {
    std::ofstream cfg(root / "data" / "server.toml", std::ios::binary);
    cfg << "online_version_min = 2\nname = \"Vote Test Relay\"\nidentity_master_key = \"" << ident::ToHex(Keys(200).pub, 32) << "\"\n";
  }
  // The clock is moved forward to pass the waits; nobody times out meanwhile.
  g_test_session_timeout_ms.store(int64_t(1) << 40);
  g_test_link_ttl_ms.store(1500);
  g_test_settled_ms.store(1000);
  g_test_together_ms.store(0);
#if defined(__APPLE__)
  // Only macOS is known to have one loopback address; elsewhere a failed bind fails the checks.
  g_own_addresses = SecondLoopback();
  if (!g_own_addresses)
    std::puts("SKIP: the checks that tell players apart by address: needs a second loopback address "
              "(127.0.0.2 cannot be bound on this system)");
#endif
  g_identity_reload_ms.store(150);
  TestLogCapture capture(root / "relay.log");
  uint16_t port = 0;
  for (int i = 0; i < 100 && !port; ++i) {
    const socket_t u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), t = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001);
    socklen_t n = sizeof(a);
    if (bind(u, reinterpret_cast<sockaddr*>(&a), n) == 0 && getsockname(u, reinterpret_cast<sockaddr*>(&a), &n) == 0) {
      const uint16_t got = ntohs(a.sin_port);
      a.sin_port = htons(static_cast<uint16_t>(got + 1));
      if (got < 65535 && bind(t, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) port = got;
    }
    LARECOMP_CLOSESOCK(u);
    LARECOMP_CLOSESOCK(t);
  }
  std::vector<std::string> text = {"larecomp_relay_server", "--bind", "127.0.0.1", "--port", std::to_string(port),
                                   "--data-dir", (root / "data").string()};
  std::vector<char*> args;
  for (auto& t : text) args.push_back(t.data());
  std::thread relay([&] { larecomp_relay_program_main(static_cast<int>(args.size()), args.data()); });
  for (int i = 0; i < 200 && !g_http_bound; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  Check(g_http_bound, "the relay starts");
  for (auto [kind, size] : {std::pair{vk::Ask::kHere, sizeof(vk::HereAsk)}, {vk::Ask::kRoster, sizeof(vk::RosterAsk)},
                            {vk::Ask::kStart, sizeof(vk::StartAsk)}, {vk::Ask::kCast, sizeof(vk::CastAsk)}}) {
    uint8_t data[16] = {uint8_t(kind)};
    Check(vk::ValidRequest(data, size) && !vk::ValidRequest(data, size-1) && !vk::ValidRequest(data, size+1),
          "each request has exactly one size");
  }
  uint8_t bad[6] = {uint8_t(vk::Ask::kCast),0,0,0,0,2};
  Check(!vk::ValidRequest(bad, 6) && !vk::ValidRequest(bad+1, 1), "only defined requests and choices");
  Peer probe{};
  probe.votes_until = 100;
  probe.registered_version = 2;
  Check(!probe.CanVote(10), "version two has no votes");
  probe.registered_version = 3;
  Check(probe.CanVote(99) && !probe.CanVote(100), "a capability expires");
  GameLink edge;
  edge.Answer(3000, 2999);
  edge.Answer(4000, 3000);
  Check(edge.first_ms == 3000, "continuous traffic keeps its age");
  edge.Answer(5000, 3000);
  Check(edge.first_ms == 5000, "a gap in either direction restarts the clock");
  std::unordered_map<uint64_t, GameLink> edges{{LinkKey(2,3), edge}, {LinkKey(1,2), edge}, {LinkKey(1,3), edge}};
  DropEdges(edges, 2);
  Check(edges.size() == 1 && edges.count(LinkKey(1,3)), "leaving clears both directions only for that player");
  {
    Game old(port, 401, "Earlier", 201, 201), current(port, 402, "Current", 202, 202);
    old.version = 2;
    Check(Join(old) && Join(current), "both versions register on minimum two");
    Games pair{&old, &current};
    auto ask = [&] {
      old.AskRoster();
      current.AskRoster();
      return false;
    };
    Until(pair, pair, ask, 1500);
    current.Start(old.vip, 44);
    Until(pair, pair, ask, 400);
    Check(old.heard.count(current.vip) && current.heard.count(old.vip) && old.roster.empty() &&
          current.roster.empty() && current.answers.empty(), "minimum two carries game data without votes");
    const auto cfg = root / "data" / "server.toml";
    auto settings = File(cfg);
    settings[settings.find("= 2")+2] = '3';
    std::ofstream(cfg, std::ios::binary) << settings;
    old.heard.clear();
    Check(Until(pair, pair, [&] { ask(); return current.roster.size() == 1 && old.heard.count(current.vip); }),
          "after reload existing players stay until they leave, only version three has a roster");
    Check(old.roster.empty(), "version two stays outside voting after reload");
    g_identity_reload_ms.store(5000);
  }
  const bool load = argc == 2 && std::string(argv[1]) == "--load";
  if (load) {
    OpenRooms(port);
  } else {
    Votes(port);
    Together(port);
    Greetings(port);
    Market(port);
    OldGames(port);
    Owner(port, root / "data");
  }
  g_stop_requested = true;
  relay.join();
  const std::string log = capture.Finish();
  if (!load) Check(log.find("PASSED, 2 yes 0 no of 3") != std::string::npos, "the log has the result");
  if (g_failures) std::fputs(log.c_str(), stderr);
  std::error_code ec;
  fs::remove_all(root, ec);
  if (!g_failures) std::puts("relay_vote_test: all passed");
  return g_failures ? 1 : 0;
}

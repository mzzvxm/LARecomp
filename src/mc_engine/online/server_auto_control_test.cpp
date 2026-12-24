// AUTO against a pair of servers of its own on this machine (server_auto_control.h): chosen delays, versions
// and counts, one that never answers, one that is full, and the settings the releases before this one saved.
//   cmake --build <build dir> --target larecomp_server_auto_control_test, then run it (exit 0 = passed).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using TestSocket = SOCKET;
static void CloseTest(TestSocket s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using TestSocket = int;
static void CloseTest(TestSocket s) { close(s); }
#endif

#include "protocol/browser_protocol.h"
#include "server_auto_control.h"

namespace au = larecomp::server_auto;
namespace br = larecomp::browser;
using au::Side;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) std::printf("FAIL: %s\n", what), ++g_failed;
}

// A server that answers the details and version queries, after a delay.
struct FakeServer {
    std::atomic<int> delay_ms{0}, players{0}, newest{2};
    std::atomic<bool> silent{false}, stop{false};
    TestSocket s{};
    uint16_t port = 0;
    std::thread thread;

    FakeServer() {
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &at.sin_addr);
        bind(s, reinterpret_cast<sockaddr*>(&at), sizeof(at));
        socklen_t len = sizeof(at);
        getsockname(s, reinterpret_cast<sockaddr*>(&at), &len);
        port = ntohs(at.sin_port);
        thread = std::thread([this] { Run(); });
    }
    ~FakeServer() {
        stop = true;
        thread.join();
        CloseTest(s);
    }
    void Run() {
        while (!stop) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(s, &set);
            timeval wait{0, 20000};
            if (select(int(s) + 1, &set, nullptr, nullptr, &wait) <= 0) continue;
            char in[2048];
            sockaddr_in from{};
            socklen_t len = sizeof(from);
            const int n = int(recvfrom(s, in, sizeof(in), 0, reinterpret_cast<sockaddr*>(&from), &len));
            if (n < int(sizeof(br::Header)) + 4 || silent) continue;
            br::Header h;
            std::memcpy(&h, in, sizeof(h));
            std::vector<char> out;
            if (h.type == br::kDetailsQuery) {
                br::DetailsMsg a{};
                std::memcpy(&a.hdr, in, sizeof(a.hdr));
                a.hdr.type = br::kDetails;
                std::memcpy(&a.token, in + sizeof(br::Header), 4);
                a.players = static_cast<decltype(a.players)>(players.load());
                out.assign(reinterpret_cast<char*>(&a), reinterpret_cast<char*>(&a) + sizeof(a));
            } else if (h.type == br::kOnlineVersionQuery) {
                out.assign(in, in + n);
                out[offsetof(br::Header, type)] = static_cast<char>(br::kOnlineVersion);
                const uint32_t range[2] = {1, static_cast<uint32_t>(newest.load())};
                std::memcpy(out.data() + sizeof(br::Header) + 4, range, sizeof(range));
            } else if (h.type == br::kRoomsQuery) {
                out.assign(in, in + n);  // no rooms: the query comes back as an empty page
                out[offsetof(br::Header, type)] = static_cast<char>(br::kRooms);
            } else {
                continue;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms.load()));
            sendto(s, out.data(), int(out.size()), 0, reinterpret_cast<sockaddr*>(&from), len);
        }
    }
};

// The game as AUTO sees it: a saved server, a live one that can be held for now, and what was written.
struct FakeHost : au::Host {
    std::string saved = "play.larecomp.com:443", held;
    bool online = false, session = false;
    std::vector<std::string> writes;
    std::string Server() override { return held.empty() ? saved : held; }
    bool switching = false;
    bool OnlineLive() override { return online; }
    bool Connected() override { return online && !switching; }
    bool SessionUp() override { return session; }
    void Hold(const std::string& a) override { held = a; }
    void Release() override { held.clear(); }
    void Save(bool is_auto, bool default_server) override {
        if (default_server) saved = "play.larecomp.com:443";
        else saved = Server();
        if (!online || !default_server) held.clear();
        writes.push_back(std::string(is_auto ? "auto " : "own ") + saved);
    }
    void SavePick(Side side) override { writes.push_back(side == Side::kEurope ? "pick europe" : "pick us"); }
    std::vector<std::string> kept;
    void Keep(const std::string& address) override { kept.push_back(address); }
};

struct Pair {
    FakeServer us, europe;
    std::atomic<int> rounds{0};
    au::Watcher::Ask Ask() {
        const uint16_t a = us.port, b = europe.port;
        return [this, a, b](Side side, const std::function<void(const au::Answer&)>& tell) {
            ++rounds;
            au::Probe("127.0.0.1", side == Side::kUs ? a : b, tell);
        };
    }
};

long long Ms(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}

au::Saved Nothing() {
    au::Saved saved;
    saved.online = true;
    return saved;
}

// Probes that were not waited for end by themselves before the fake servers go away.
void Settle() { std::this_thread::sleep_for(std::chrono::milliseconds(2500)); }

void Probes() {
    Pair pair;
    pair.us.delay_ms = 40, pair.us.players = 7;
    au::Answer last;
    au::Probe("127.0.0.1", pair.us.port, [&](const au::Answer& a) { last = a; });
    Check(last.answered && last.compatible && last.players == 7 && last.ping_ms >= 35 && last.ping_ms < 200,
          "a server's ping, version and count");
    pair.us.newest = 1;
    au::Probe("127.0.0.1", pair.us.port, [&](const au::Answer& a) { last = a; });
    Check(last.answered && !last.compatible, "one that does not take this version");
    pair.europe.silent = true;
    last = {};
    au::Probe("127.0.0.1", pair.europe.port, [&](const au::Answer& a) { last = a; });
    Check(!last.answered && !au::Usable(last), "one that never answers");
}

// What AUTO sets before going online, for one pair of servers.
std::string Picked(int us_ms, int europe_ms, void (*also)(Pair&) = nullptr) {
    Pair pair;
    pair.us.delay_ms = us_ms;
    pair.europe.delay_ms = europe_ms;
    if (also) also(pair);
    FakeHost host;
    au::Control control(host, pair.Ask());
    control.Start(Nothing());
    control.BeforeOnline();
    const std::string at = host.Server();
    Settle();
    return at;
}

void Choices() {
    const std::string us = "play.larecomp.com:443", europe = "eu.larecomp.com:443";
    Check(Picked(120, 10) == europe, "the much closer server");
    Check(Picked(10, 120) == us, "the default when it is closer");
    Check(Picked(30, 30) == us, "the default on a tie");
    Check(Picked(120, 10, [](Pair& p) { p.europe.newest = 1; }) == us, "not one that refuses this version");
    Check(Picked(120, 10, [](Pair& p) { p.europe.players = au::kFullPlayers; }) == us, "not a full one");
    Check(Picked(10, 10, [](Pair& p) { p.us.silent = true; }) == europe, "the other when one is silent");
    Check(Picked(10, 10, [](Pair& p) { p.us.silent = true, p.europe.silent = true; }) == us,
          "the default when neither answers");
}

void Waits() {
    Pair pair;
    pair.europe.silent = true;
    pair.us.delay_ms = 20;
    FakeHost host;
    au::Control control(host, pair.Ask());
    const auto began = std::chrono::steady_clock::now();
    control.Start(Nothing());
    Check(Ms(began) < 200, "starting waits for nobody");
    control.BeforeOnline();
    Check(Ms(began) < 1300, "going online waits a second at most");
    Settle();
}

// What 1.0.0 to 1.0.2 left in larecomp.toml, and what is made of it.
void SavedSettings() {
    struct Case {
        std::optional<std::string> server;
        std::optional<bool> is_auto;
        bool moved;
        const char* what;
    };
    const Case cases[] = {
        {std::nullopt, {}, true, "nothing saved"},
        {"play.larecomp.com:443", {}, true, "the default saved by name"},
        {"62.83.235.134:443", {}, true, "the default saved by number"},
        {"62.83.162.74:443", {}, true, "the default saved by its former number"},
        {"play.larecomp.com:31000", {}, false, "another port"},
        {"eu.larecomp.com:443", {}, false, "the European server saved by hand"},
        {"my.server.test:31000", {}, false, "a private server"},
        {"play.larecomp.com:443", false, false, "AUTO switched off"},
        {"my.server.test:31000", true, false, "a server an older game saved after AUTO was on"},
    };
    for (const Case& c : cases) {
        Pair pair;
        pair.us.delay_ms = 100;
        pair.europe.delay_ms = 5;
        FakeHost host;
        if (c.server) host.saved = *c.server;
        au::Control control(host, pair.Ask());
        au::Saved saved = Nothing();
        saved.server = c.server;
        saved.is_auto = c.is_auto;
        control.Start(saved);
        control.BeforeOnline();
        Check((host.Server() == "eu.larecomp.com:443" && c.moved) ||
                  (!c.moved && host.held.empty() && control.Auto() == false),
              c.what);
        for (const std::string& w : host.writes) Check(w == "pick europe", "only the pick is written down");
        Settle();
    }
}

void NeverMoved() {
    Pair pair;
    pair.us.delay_ms = 100;
    FakeHost host;
    au::Control control(host, pair.Ask());
    au::Saved fixed = Nothing();
    fixed.fixed = true;
    control.Start(fixed);
    control.BeforeOnline();
    Check(host.held.empty() && !control.Auto(), "a server from the command line stays");

    FakeHost busy;
    busy.online = true;
    au::Control session(busy, pair.Ask());
    session.Start(Nothing());
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    session.Tick();
    Check(busy.held.empty(), "no move while online");
    busy.session = true;
    session.BeforeOnline();
    Check(busy.held.empty(), "nor in a session");
    Check(!session.QuickMatch(), "Quick Match does not move in a session");
    busy.session = busy.online = false;
    session.Tick();
    Check(busy.held == "eu.larecomp.com:443" && busy.saved == "play.larecomp.com:443",
          "offline the pick is set, and the saved server stays");
    busy.online = true;
    Check(session.Label() == "AUTO (EUROPE)", "the label of an automatic pick");
    busy.online = false;
    session.Choose();
    session.Tick();
    Check(busy.held.empty() && !session.Auto() && session.Label() == "US", "a server the player names ends it");
    session.Resume();
    Check(session.Auto(), "unless that server did not answer");
    Settle();
}

void Offline() {
    Pair pair;
    FakeHost host;
    au::Control control(host, pair.Ask());
    control.Start({});
    control.Tick();
    control.MenuShown();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Check(pair.rounds == 0 && control.Label() == "AUTO", "offline, SYSTEM LINK asks nobody and names no place");
    control.SetAuto(false);
    control.SetAuto(true);
    control.MenuShown();
    Check(pair.rounds == 0, "nor does switching the box");
    control.Refresh(au::Control::kStaleMs);
    Check(pair.rounds == 0, "nor the server browser");
    host.online = true;
    control.Refresh(au::Control::kStaleMs);
    Settle();
    Check(pair.rounds == 2, "online, the server browser asks");
}

void Switches() {
    Pair pair;
    pair.us.delay_ms = 100;
    FakeHost host;
    host.saved = "my.server.test:31000";
    au::Control control(host, pair.Ask());
    au::Saved saved = Nothing();
    saved.server = host.saved;
    control.Start(saved);
    Check(control.Label() == "CUSTOM" && pair.rounds == 0, "a private server asks nobody");
    control.SetAuto(true);
    control.BeforeOnline();
    Check(host.writes.front() == "auto play.larecomp.com:443" && host.Server() == "eu.larecomp.com:443",
          "switched on: the default is saved and the pick used");
    Check(host.kept == std::vector<std::string>{"my.server.test:31000"}, "and the player's own server is kept");
    control.SetAuto(false);
    Check(host.saved == "eu.larecomp.com:443" && host.writes.back() == "own eu.larecomp.com:443",
          "switched off: the server in use stays, as the player's own");
    control.SetAuto(true);
    Check(host.kept.size() == 1, "an official server is not added to my servers");
    Settle();
}

// A player on one of the two, and the other players on each, on a short clock.
struct Online {
    static constexpr long long kSettle = 300, kGone = 1500;
    // A round of questions takes a while to end, and the one asked once the player is counted follows it.
    static constexpr int kCounted = 2500;
    Pair pair;
    FakeHost host;
    au::Control control;
    const std::string us = "play.larecomp.com:443", europe = "eu.larecomp.com:443";

    // `us_others` and `europe_others` leave this player out, who is counted where it is.
    Online(int us_others, int europe_others) : control(host, pair.Ask(), kSettle, kGone) {
        host.saved = us;
        pair.us.players = us_others;
        pair.europe.players = europe_others;
        au::Saved saved;
        saved.server = host.saved;
        saved.is_auto = false;
        control.Start(saved);
    }
    void Connect() {
        host.online = true;
        control.BeforeOnline();
        // The counts the automatic choice would have asked for are from before the server counted this player.
        control.Refresh(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        control.Tick();
        (host.held.empty() ? pair.us : pair.europe).players += 1;
    }
    void Wait(int ms) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < until) {
            control.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    // The move as the game makes it: the server changes, and the player is counted there.
    bool Press() {
        const std::optional<std::string> to = control.QuickMatch();
        if (!to) return false;
        host.switching = true;
        control.Tick();
        auto& from = host.held == europe ? pair.europe : pair.us;
        auto& there = *to == europe ? pair.europe : pair.us;
        host.held = *to == us ? std::string() : *to;
        there.players += 1;
        (void)from;  // the server left still counts the player for a while
        host.switching = false;
        control.Tick();
        return true;
    }
};

void QuickMatch() {
    {
        // Alone on US, one player in Europe: one move, and no way back and forth.
        Online at(0, 1);
        Check(!at.control.QuickMatch(), "nothing moves while offline");
        at.Connect();
        Check(!at.Press(), "nor before the server counts this player");
        at.Wait(Online::kCounted);
        Check(at.Press(), "alone here and somebody there: that search runs there");
        Check(at.host.Server() == at.europe && at.host.writes.empty(), "and nothing is written down");
        at.Wait(Online::kCounted);
        Check(!at.Press(), "a second press stays");
        at.Wait(Online::kCounted);
        Check(!at.Press() && at.host.Server() == at.europe, "and so does a third");
        // Offline and on again: the move has ended, and there is one more.
        at.host.online = false;
        at.control.Tick();
        at.control.BeforeOnline();
        Check(at.host.held.empty(), "the move ends at the next switch on");
    }
    {
        // One other player on each: pressed soon after going online, the player stays with the one here.
        Online at(1, 1);
        at.Connect();
        Check(!at.Press(), "somebody is here, pressed at once");
        at.Wait(Online::kCounted);
        Check(!at.Press() && at.host.Server() == at.us, "and pressed again");
    }
    {
        // Only a press after the counts arrived moves.
        Online at(0, 2);
        at.pair.us.delay_ms = 400, at.pair.europe.delay_ms = 400;
        at.Connect();
        at.Wait(500);
        Check(!at.Press(), "counts still on their way: the search stays");
        at.Wait(Online::kCounted * 2);
        Check(at.Press(), "once they are in it moves");
    }
    {
        // A server just left may still count this player.
        Online at(0, 1);
        at.host.saved = at.europe;
        at.host.held.clear();
        at.host.online = true;
        at.pair.europe.players = 1;
        at.pair.us.players = 0;
        at.control.Tick();
        at.host.online = false;
        at.control.Tick();
        at.host.saved = at.us;
        at.host.online = true;
        at.pair.us.players = 1;
        at.control.Tick();
        at.Wait(700);
        Check(!at.Press(), "not to a server left a moment ago");
        at.Wait(1200);
        at.control.Refresh(0);
        at.Wait(200);
        Check(at.Press(), "after it has had time to notice, it may");
    }
    Settle();
}

}  // namespace

// Joining somebody on the other official server: nothing is saved, and the next switch online ends it.
void Visits() {
    Online game(0, 0);
    game.Connect();
    game.host.held = game.europe;
    game.control.Visiting();
    game.host.online = false;
    game.control.Tick();
    Check(game.host.held == game.europe, "the visit lasts until online is switched on again");
    game.host.online = true;
    game.control.BeforeOnline();
    Check(game.host.held.empty() && game.host.writes.empty(), "then the player's own server is back, nothing saved");
    Settle();
}

int main() {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    Probes();
    Choices();
    Waits();
    SavedSettings();
    NeverMoved();
    Switches();
    Offline();
    QuickMatch();
    Visits();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

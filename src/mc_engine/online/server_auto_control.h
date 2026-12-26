// AUTO at work: asks the two official servers in the background and decides, from their answers and what the
// player saved, which one the game is set to (server_auto.h has the rules).
//
// Free of the SDK and the settings, so a test drives it: the game hands it a Host (server_auto_game.cpp).
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "server_auto.h"

namespace larecomp::server_auto {

// One server's answers over a few tries, told after each try. Blocking.
void Probe(const std::string& host, uint16_t port, const std::function<void(const Answer&)>& tell);

// What both servers last answered. Asking runs on threads of its own, which may outlive this object.
class Watcher {
 public:
    using Ask = std::function<void(Side, const std::function<void(const Answer&)>&)>;
    explicit Watcher(Ask ask);

    // Starts a round unless one is running.
    void Request();
    // Waits until both servers were heard from, or given up on, in the round asked last: at most until
    // kLongestWaitMs after it began.
    void Wait();
    // Both were heard from, or given up on, in the round asked last.
    bool Heard() const;
    // What a server answered in the round asked last; an unanswered one until it was heard from.
    Answer Latest(Side side) const;
    // How long ago the latest answers were asked for, -1 before the first round.
    long long AgeMs() const;

 private:
    struct State;
    Ask ask_;
    std::shared_ptr<State> state_;
};

struct Saved {
    std::optional<bool> is_auto;             // mcla_online_auto, when it is written down
    std::optional<std::string> server;       // the saved mcla_online_server as shown, "host" or "host:port"
    int port = kRelayPort;                   // the saved port, for a server line without one
    bool fixed = false;                      // the server was given on the command line: this run keeps it
    Side last = Side::kUs;                   // what AUTO picked the time before
    bool online = false;                     // the game starts online
};

// The game as AUTO sees it. None of these may call back into Control.
class Host {
 public:
    virtual ~Host() = default;
    virtual std::string Server() = 0;        // "host:port" as shown: what the game is set to now
    virtual bool OnlineLive() = 0;  // online, or being switched or moved
    virtual bool Connected() = 0;   // online on Server() with no switch or change of server under way
    virtual bool SessionUp() = 0;
    virtual void Hold(const std::string& address) = 0;  // this server for now, never saved
    virtual void Release() = 0;                         // back to the player's own
    virtual void Save(bool is_auto, bool default_server) = 0;
    virtual void SavePick(Side side) = 0;
    // A server of the player's own that the box is about to replace: it goes to "my servers".
    virtual void Keep(const std::string& address) = 0;
};

class Control {
 public:
    static constexpr long long kStaleMs = 30000;  // answers older than this are asked for again
    static constexpr long long kQuickMs = 12000;  // and Quick Match moves only on ones newer than this
    static constexpr long long kSettleMs = 5000;  // until a server just connected to counts this player
    static constexpr long long kGoneMs = 20000;   // a server counts a player who left for up to 15 s
    static constexpr long long kMenuMs = 10000;   // how often the counts are asked for under SYSTEM LINK

    Control(Host& host, Watcher::Ask ask, long long settle_ms = kSettleMs, long long gone_ms = kGoneMs);

    void Start(const Saved& saved);
    bool Auto() const;

    // Offline and out of a session, the game is set to the current pick. Cheap, called often.
    void Tick();
    // Online is about to be switched on: waits for the answers (at most kLongestWaitMs from asking) and sets
    // the server. A move made for one Quick Match ends here.
    void BeforeOnline();
    // The server browser is up, and online is on: asks again when the answers are older than `older_than_ms`.
    void Refresh(long long older_than_ms);
    // SYSTEM LINK is up: keeps the counts fresh while online, and asks nobody while offline.
    void MenuShown();
    // Quick Match is about to search: the address of the other official server when it should run there. Once
    // per time online, and only on counts asked for after this player was counted; otherwise the search stays.
    std::optional<std::string> QuickMatch();
    // Joining a friend on the other official server: its address, when the server in use is one of the two.
    std::optional<std::string> OtherOfficial();
    // The caller changed server for now, to join somebody there: the next switch online ends that.
    void Visiting();
    // The player named a server themselves. The caller switches to it and saves it.
    void Choose();
    // That server did not answer: AUTO is on again, as it was.
    void Resume();
    // The player switched AUTO on or off.
    void SetAuto(bool on);
    // "AUTO (US)", "US", "EUROPE" or "CUSTOM".
    std::string Label();

 private:
    void Apply(bool switching_on);
    void Observe();

    Host& host_;
    Watcher watcher_;
    mutable std::mutex mutex_;
    bool auto_ = false;
    bool fixed_ = false;
    bool held_ = false;
    bool take_over_ = false;  // AUTO was switched on over a server of the player's own
    Side last_ = Side::kUs;
    const long long settle_ms_, gone_ms_;
    bool moved_ = false;   // Quick Match has moved the player since online was switched on
    bool asked_ = false;   // the counts were asked for on this connection
    std::string connected_to_;
    std::optional<std::chrono::steady_clock::time_point> connected_;
    std::optional<std::chrono::steady_clock::time_point> left_[2];  // when each official server was left
};

}  // namespace larecomp::server_auto

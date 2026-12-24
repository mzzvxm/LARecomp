#include "server_auto_control.h"

#include <algorithm>
#include <cstdlib>
#include <thread>
#include <utility>
#include <vector>

#include "server_browser/browser_query.h"

namespace larecomp::server_auto {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kTries = 3;

std::optional<Side> SideOf(const std::string& address) {
    std::string host = address;
    uint16_t port = browser::kDefaultRelayPort;
    browser::SplitHostPort(address, host, port);
    return OfficialSide(host, port);
}

}  // namespace

void Probe(const std::string& host, uint16_t port, const std::function<void(const Answer&)>& tell) {
    browser::Target target;
    target.host = host;
    target.port = port;
    target.address = host + ":" + std::to_string(port);
    browser::Options options;
    options.fetch_icons = false;
    Answer best;
    for (int i = 0; i < kTries; ++i) {
        std::vector<uint8_t> icon;
        const browser::ServerView v = browser::QueryServer(target, 0, options, icon);
        if (v.answered) {
            best.answered = true;
            best.ping_ms = BestPing({best.ping_ms, v.ping_ms});
            best.compatible = online_version::IsCompatible(v.online_fit);
            best.players = std::max(v.players, 0);
        }
        // A try that was not answered says nothing yet: the next one may be.
        if (best.answered) tell(best);
        // A server that is silent twice is not waited for a third time.
        if (!best.answered && i >= 1) return;
    }
}

struct Watcher::State {
    mutable std::mutex mutex;
    std::condition_variable told;
    Answer answer[2];
    bool heard[2] = {};
    int running = 0;
    Clock::time_point asked{};
    bool ever = false;
};

Watcher::Watcher(Ask ask) : ask_(std::move(ask)), state_(std::make_shared<State>()) {}

void Watcher::Request() {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->running) return;
    state_->running = 2;
    state_->asked = Clock::now();
    state_->ever = true;
    state_->heard[0] = state_->heard[1] = false;
    state_->answer[0] = state_->answer[1] = Answer{};
    for (Side side : {Side::kUs, Side::kEurope}) {
        std::thread([state = state_, ask = ask_, side] {
            const int i = static_cast<int>(side);
            ask(side, [&](const Answer& a) {
                std::lock_guard<std::mutex> l(state->mutex);
                state->answer[i] = a;
                state->heard[i] = true;
                state->told.notify_all();
            });
            std::lock_guard<std::mutex> l(state->mutex);
            state->heard[i] = true;
            --state->running;
            state->told.notify_all();
        }).detach();
    }
}

void Watcher::Wait() {
    std::unique_lock<std::mutex> lock(state_->mutex);
    if (!state_->ever) return;
    state_->told.wait_until(lock, state_->asked + std::chrono::milliseconds(kLongestWaitMs),
                            [&] { return state_->heard[0] && state_->heard[1]; });
}

bool Watcher::Heard() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->heard[0] && state_->heard[1];
}

Answer Watcher::Latest(Side side) const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->answer[static_cast<int>(side)];
}

long long Watcher::AgeMs() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->ever) return -1;
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - state_->asked).count();
}

Control::Control(Host& host, Watcher::Ask ask, long long settle_ms, long long gone_ms)
    : host_(host), watcher_(std::move(ask)), settle_ms_(settle_ms), gone_ms_(gone_ms) {}

// Follows the connection: since when the player is on which server, and when each was left.
void Control::Observe() {
    const bool connected = host_.OnlineLive() && host_.Connected();
    const std::string server = connected ? host_.Server() : std::string();
    if (connected_ && (!connected || server != connected_to_)) {
        if (const std::optional<Side> side = SideOf(connected_to_)) left_[static_cast<int>(*side)] = Clock::now();
        connected_.reset();
    }
    // Switched off, so the next time online may have its move again. A change of server is not that.
    if (!host_.OnlineLive()) moved_ = false;
    if (!connected) return;
    if (!connected_) {
        connected_ = Clock::now();
        connected_to_ = server;
        asked_ = false;
    }
    // Once the server counts this player, the counts are asked for, ready for a Quick Match.
    const long long since = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - *connected_).count();
    if (!asked_ && since >= settle_ms_ && (auto_ || SideOf(server))) {
        watcher_.Request();
        const long long age = watcher_.AgeMs();
        asked_ = age >= 0 && age <= since - settle_ms_;  // not a round that was still running from before
    }
}

void Control::Start(const Saved& saved) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::optional<std::string> saved_host;
    uint16_t port = static_cast<uint16_t>(saved.port);
    if (saved.server) {
        std::string host = *saved.server;
        browser::SplitHostPort(*saved.server, host, port);
        saved_host = host;
    }
    fixed_ = saved.fixed;
    auto_ = !fixed_ && Applies(saved.is_auto, saved_host, port);
    last_ = saved.last;
    // Nothing is sent for a player who is not starting online, and somebody on a server of their own asks neither.
    if (saved.online && (auto_ || SideOf(host_.Server()))) watcher_.Request();
}

bool Control::Auto() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return auto_;
}

// Sets the game to the pick from the latest answers, or to the last pick before there are any.
void Control::Apply(bool switching_on) {
    if (!auto_ || host_.SessionUp() || (!switching_on && host_.OnlineLive())) return;
    const Answer us = watcher_.Latest(Side::kUs), europe = watcher_.Latest(Side::kEurope);
    // Going online takes what there is after its wait; before that, one server's answer alone moves nobody.
    const bool known = (switching_on || watcher_.Heard()) && (us.answered || europe.answered);
    Side pick = known ? Pick(us, europe, last_) : last_;
    if (pick == Side::kEurope && server_alias::EuropeName().empty()) pick = Side::kUs;
    if (known && pick != last_) {
        last_ = pick;
        host_.SavePick(pick);
    }
    // The default is the player's own saved server, so going back to it is letting go of the other.
    if (pick == Side::kUs && held_) {
        host_.Release();
        held_ = false;
    }
    const std::optional<Side> now = SideOf(host_.Server());
    // A server that is neither of the two was named by the player in this run.
    if (now != pick && (now || take_over_)) {
        host_.Hold(AddressOf(pick));
        held_ = true;
    }
    take_over_ = false;
}

void Control::Tick() {
    std::lock_guard<std::mutex> lock(mutex_);
    Observe();
    Apply(false);
}

void Control::BeforeOnline() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (held_ && !host_.SessionUp()) {
        host_.Release();
        held_ = false;
    }
    if (!auto_ || host_.SessionUp()) return;
    const long long age = watcher_.AgeMs();
    if (age < 0 || age > kStaleMs) watcher_.Request();
    watcher_.Wait();
    Apply(true);
}

void Control::Refresh(long long older_than_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    // With online off the browser says so and lists nothing: nobody is asked for it either.
    if (!host_.OnlineLive()) return;
    const long long age = watcher_.AgeMs();
    if ((auto_ || SideOf(host_.Server())) && (age < 0 || age > older_than_ms)) watcher_.Request();
}

void Control::MenuShown() {
    std::lock_guard<std::mutex> lock(mutex_);
    Observe();
    if (!connected_ || !asked_ || !(auto_ || SideOf(connected_to_))) return;
    if (watcher_.AgeMs() > kMenuMs) watcher_.Request();
}

// Never waits: the counts are there already, or the search stays where it is.
std::optional<std::string> Control::QuickMatch() {
    std::lock_guard<std::mutex> lock(mutex_);
    Observe();
    if (fixed_ || moved_ || !connected_) return std::nullopt;
    const std::optional<Side> current = SideOf(connected_to_);
    if (!current) return std::nullopt;
    const long long since = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - *connected_).count();
    if (since < settle_ms_) return std::nullopt;
    // Counts from before this player was counted would take another player for this one.
    const long long age = watcher_.AgeMs();
    if (age < 0 || age > since - settle_ms_ || age > kQuickMs) {
        watcher_.Request();
        return std::nullopt;
    }
    if (!watcher_.Heard()) return std::nullopt;
    const Side other = *current == Side::kUs ? Side::kEurope : Side::kUs;
    // A server just left may still count this player as somebody to play with.
    const auto& left = left_[static_cast<int>(other)];
    if (left && Clock::now() - *left < std::chrono::milliseconds(gone_ms_)) return std::nullopt;
    const std::optional<Side> to = QuickMatchMove(current, watcher_.Latest(*current), true, watcher_.Latest(other),
                                                  host_.SessionUp());
    if (!to || HostOf(*to).empty()) return std::nullopt;
    moved_ = true;
    held_ = true;
    return AddressOf(*to);
}

std::optional<std::string> Control::OtherOfficial() {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::optional<Side> current = SideOf(host_.Server());
    if (!current) return std::nullopt;
    const Side other = *current == Side::kUs ? Side::kEurope : Side::kUs;
    if (HostOf(other).empty()) return std::nullopt;
    return AddressOf(other);
}

void Control::Visiting() {
    std::lock_guard<std::mutex> lock(mutex_);
    held_ = true;
}

void Control::Choose() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (held_) host_.Release();
    held_ = false;
    auto_ = false;
}

void Control::Resume() {
    std::lock_guard<std::mutex> lock(mutex_);
    auto_ = !fixed_;
}

void Control::SetAuto(bool on) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (fixed_) return;
    if (on && held_ && !host_.OnlineLive()) {
        host_.Release();
        held_ = false;
    }
    auto_ = on;
    take_over_ = on;
    if (on && !SideOf(host_.Server())) host_.Keep(host_.Server());
    // Switched on: the saved server goes back to the plain default, which older versions read as it is.
    // Switched off: the server AUTO had picked stays, as the player's own.
    host_.Save(on, on);
    if (!on) held_ = false;
    if (host_.OnlineLive()) watcher_.Request();
}

std::string Control::Label() {
    std::lock_guard<std::mutex> lock(mutex_);
    // Offline nobody has been asked, so no place is named.
    if (auto_ && !host_.OnlineLive()) return "AUTO";
    const std::optional<Side> side = SideOf(host_.Server());
    if (!side) return "CUSTOM";
    const std::string where = *side == Side::kEurope ? "EUROPE" : "US";
    return auto_ ? "AUTO (" + where + ")" : where;
}

}  // namespace larecomp::server_auto

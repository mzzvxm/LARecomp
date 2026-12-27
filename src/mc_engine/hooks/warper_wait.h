#pragma once
// Before its camera flies to a race or a garage, the warper (hooks/warper.cpp) holds the camera
// while the game gets the place ready, and several of those waits have no end of their own: the
// picture then stays above the city with the game still drawing. This is the decision alone: what
// the wait is held by, when to say so in the log and when to end it.
//
// The order is the game's own (sub_8221BE98). State 11 waits on other things, as do states 12 and
// 17, and states 14 and 16 only on the city, which the game gives up on by itself.

#include <cstdint>

namespace mc::warper_wait {

enum class Blocker {
    kNone,
    kFirstMove,  // the camera's move to where it waits has not reported its end
    kTimeWarp,   // the game's time scale is not back to 1
    kSpeech,     // state 11: the cutscene's voice lines are not loaded
    kSaving,     // a save has not finished
    kSaveFailed, // the last save did not succeed
    kScene,      // the race script has not said its scene is ready
    kCutscene,   // states 12 and 17: the cutscene camera is not ready
    kOther,      // nothing above: the city around the destination, or a check not read here
};

inline const char* Text(Blocker b) {
    switch (b) {
        case Blocker::kNone: return "nothing";
        case Blocker::kFirstMove: return "the camera's first move to end";
        case Blocker::kTimeWarp: return "the time scale to return to 1";
        case Blocker::kSpeech: return "the cutscene's voice lines to load";
        case Blocker::kSaving: return "a save to finish";
        case Blocker::kSaveFailed: return "a save to succeed (the last one did not)";
        case Blocker::kScene: return "the race script to have its scene ready";
        case Blocker::kCutscene: return "the cutscene camera";
        case Blocker::kOther: return "the city around the destination";
    }
    return "?";
}

struct Frame {
    float dt = 0.0f;
    uint32_t state = 29;           // warper +288
    bool first_move_done = false;  // warper +273
    float time_scale = 1.0f;
    bool saving = false;           // save manager +10850
    bool save_ok = true;           // what sub_821FEC58 answers
    bool scene_ready = false;      // mcCineScript +289
    bool gps_hold = false;         // mcCineScript +292
    bool fading = false;           // warper +274, states 12 and 17
    bool speech_pending = false;   // the voice lines state 11 waits for are not loaded
    bool paused = false;           // the pause menu is open: no time passes
};

inline bool IsLoadingState(uint32_t state) {
    switch (state) {
        case 0: case 1: case 4: case 7: case 10: case 11: case 12:
        case 14: case 15: case 16: case 17: case 24:
            return true;
        default: return false;
    }
}

inline Blocker Holding(const Frame& f) {
    if (!IsLoadingState(f.state)) return Blocker::kNone;
    if (f.state == 14 || f.state == 16) return Blocker::kOther;
    if (f.state == 12 || f.state == 17) {
        if (f.fading) return Blocker::kCutscene;
        return f.first_move_done ? Blocker::kOther : Blocker::kFirstMove;
    }
    if (!f.first_move_done) return Blocker::kFirstMove;
    if (f.state == 11) {
        if (f.speech_pending) return Blocker::kSpeech;
        if (f.saving) return Blocker::kSaving;
        return f.save_ok ? Blocker::kOther : Blocker::kSaveFailed;
    }
    // A scene that is ready and not held goes straight on.
    if (f.scene_ready && !f.gps_hold) return Blocker::kOther;
    if (f.time_scale != 1.0f) return Blocker::kTimeWarp;
    if (f.saving) return Blocker::kSaving;
    if (!f.save_ok) return Blocker::kSaveFailed;
    if (!f.scene_ready) return Blocker::kScene;
    return Blocker::kOther;
}

inline constexpr float kSaySeconds = 10.0f;
inline constexpr float kSayAgainSeconds = 60.0f;  // a scene that is still not ready
inline constexpr float kWayOutSeconds = 30.0f;

// The way out for a wait that can never end, where the game can go on from it. A save has none:
// the game may be asking the player about it. A scene that is never ready has none either: the
// script itself is waiting, and a file it can't load must not be hidden.
enum class WayOut {
    kNone,
    kFinishFirstMove,  // run the move's own completion
    kResetTimeScale,   // set the time scale back to 1
};

inline WayOut WayOutOf(Blocker b) {
    switch (b) {
        case Blocker::kFirstMove: return WayOut::kFinishFirstMove;
        case Blocker::kTimeWarp: return WayOut::kResetTimeScale;
        default: return WayOut::kNone;
    }
}

struct Say {
    bool stuck = false;    // it has lasted too long: say what holds it
    bool went_on = false;  // a wait that was reported is over
    WayOut take = WayOut::kNone;  // once per wait
    Blocker blocker = Blocker::kNone;
    float seconds = 0.0f;  // of this loading state
    float held = 0.0f;     // of this blocker
    uint32_t state = 29;
};

class Watch {
public:
    Say Look(const Frame& f) {
        Say say;
        if (state_ != f.state) {
            if (said_ != Blocker::kNone) {
                say.went_on = true;
                say.blocker = said_;
                say.seconds = seconds_;
                say.state = state_;
            }
            *this = Watch{};
            state_ = f.state;
        }
        if (!IsLoadingState(f.state) || f.paused) return say;
        const Blocker holding = Holding(f);
        if (holding != holding_) {
            holding_ = holding;
            held_ = 0.0f;
            said_again_ = false;
        }
        seconds_ += f.dt;
        held_ += f.dt;

        // The frames a wait needs to finish after its way out are not a new hang.
        const bool finishing = holding == Blocker::kOther && taken_ != 0 && held_ < kSaySeconds;
        const bool news = seconds_ >= kSaySeconds && holding != said_ && !finishing;
        const bool again = holding == Blocker::kScene && said_ == holding && !said_again_ && held_ >= kSayAgainSeconds;
        const WayOut out = WayOutOf(holding);
        const bool end = held_ >= kWayOutSeconds && out != WayOut::kNone && !(taken_ & (1u << static_cast<int>(out)));
        if (news) said_ = holding;
        if (again) said_again_ = true;
        if (end) {
            taken_ |= 1u << static_cast<int>(out);
            say.take = out;
        }
        say.stuck = news || again;
        if (say.stuck || end) {
            say.blocker = holding;
            say.seconds = seconds_;
            say.held = held_;
            say.state = state_;
        }
        return say;
    }

private:
    uint32_t state_ = 29;
    float seconds_ = 0.0f;
    float held_ = 0.0f;
    Blocker holding_ = Blocker::kNone;
    Blocker said_ = Blocker::kNone;
    bool said_again_ = false;
    uint32_t taken_ = 0;
};

// A second log line, for a warper that stays busy whatever holds it: the Watch above only looks at the
// loading states and stops while the game is paused. Busy is any state but idle, or the race script still
// held behind the warp. After kSaySeconds the values are logged once, then again only when one changes.
struct State {
    uint32_t state = 29;       // warper +288
    bool interlock = false;    // mcCineScript +293
    bool scene_ready = false;  // mcCineScript +289
    bool gps_hold = false;     // mcCineScript +292
    bool first_move = false;   // warper +273
    bool saving = false;       // save manager +10850
    bool succeeded = false;    // save manager +10851
    bool save_off = false;     // save manager +10096
    bool paused = false;       // the pause menu reads as open
    bool operator==(const State&) const = default;
};

inline bool Busy(const State& s) { return s.state != 29 || s.interlock; }

inline constexpr int kStateLines = 20;  // a value that keeps flipping must not fill the log

class StateLog {
public:
    enum class Say { kNothing, kState, kOver };

    // Once a frame. After kState and kOver, seconds() is how long the warper has been busy.
    Say Look(const State& s, float dt) {
        if (!Busy(s)) {
            const bool said = lines_ > 0;
            if (said) over_ = seconds_;
            seconds_ = 0.0f;
            lines_ = 0;
            return said ? Say::kOver : Say::kNothing;
        }
        seconds_ += dt;
        if (seconds_ < kSaySeconds || lines_ >= kStateLines || (lines_ > 0 && s == said_)) return Say::kNothing;
        said_ = s;
        ++lines_;
        return Say::kState;
    }

    float seconds() const { return seconds_ > 0.0f ? seconds_ : over_; }

private:
    State said_{};
    float seconds_ = 0.0f;
    float over_ = 0.0f;
    int lines_ = 0;
};

}  // namespace mc::warper_wait

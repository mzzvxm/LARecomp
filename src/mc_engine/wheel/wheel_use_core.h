#pragma once
//
// When a wheel counts for the game, and when it takes the controls back from the gamepad.
//
// A wheel that is only plugged in must change nothing for someone playing with a gamepad or the keyboard,
// so the game does not see it until it has been used. "Used" is a change from what the wheel first read,
// never a position: a wheel can sit turned, a pedal can be held down by something, and some wheels report
// zeroes until their first report arrives or turn themselves to the middle when they are opened. No SDL and
// no guest memory here; wheel_use_test.cpp drives these rules.
//

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string_view>

namespace larecomp::wheel::use {

inline constexpr int kUnread = 256;       // an axis this close to 0 may simply not have been read yet
inline constexpr int kStill = 600;        // raw steering jitter that still counts as not moving
inline constexpr int kTurn = 2500;        // raw steering change that is a clear turn (about 34 degrees of 900)
inline constexpr int kPress = 12000;      // raw pedal change that is a pedal going down
inline constexpr int64_t kSettleMs = 1000;  // the steering has to rest this long before turns are judged

// The wheel's raw state: the steering axis, the three pedal axes (0 where it has none), buttons and hat.
struct Raw {
    int steer = 0;
    int pedal[3] = {0, 0, 0};
    uint64_t buttons = 0;
    int hat = 0;
};

// One per opened wheel: a wheel that goes away and comes back starts with a new one.
class Use {
public:
    // Feed one reading; true once the wheel has been used, and from then on.
    bool Feed(const Raw& r, int64_t now_ms) {
        const bool unread = std::abs(r.steer) <= kUnread && std::abs(r.pedal[0]) <= kUnread &&
                            std::abs(r.pedal[1]) <= kUnread && std::abs(r.pedal[2]) <= kUnread &&
                            r.buttons == 0 && r.hat == 0;
        if (!seen_) {
            if (unread) return used_;  // nothing has arrived yet: not a first reading
            seen_ = true;
            buttons_ = r.buttons;
            hat_ = r.hat;
            for (int i = 0; i < 3; ++i) pedal_[i] = r.pedal[i];
            still_at_ = r.steer;
            still_since_ = now_ms;
        }
        if (std::abs(r.steer - still_at_) > kStill) {
            still_at_ = r.steer;
            still_since_ = now_ms;
        }
        if (!settled_ && now_ms - still_since_ >= kSettleMs) {
            settled_ = true;
            steer_ = r.steer;
        }
        if (settled_ && std::abs(r.steer - steer_) > kTurn) used_ = true;
        for (int i = 0; i < 3; ++i) {
            if (std::abs(pedal_[i]) <= kUnread) {
                pedal_[i] = r.pedal[i];  // its first real value, wherever it rests
            } else if (std::abs(r.pedal[i] - pedal_[i]) > kPress) {
                used_ = true;
            }
        }
        if (r.buttons != buttons_ || r.hat != hat_) used_ = true;
        return used_;
    }
    // Another device with controls of this wheel appeared or went away: its buttons (those in `buttons`, as they
    // are now in `now`) and its pedals (bit 0..2 in `pedals`) start over, so that alone does not count as use.
    void Rebase(uint64_t buttons, uint64_t now, unsigned pedals) {
        buttons_ = (buttons_ & ~buttons) | (now & buttons);
        for (int i = 0; i < 3; ++i) {
            if (pedals & (1u << i)) pedal_[i] = 0;
        }
    }
    bool used() const { return used_; }
    // The wheel has read something and its steering has not moved for this long (force feedback's own
    // check pushes the wheel, so a wheel nobody has set up waits for that).
    bool StillFor(int64_t ms, int64_t now_ms) const { return seen_ && now_ms - still_since_ >= ms; }

private:
    bool seen_ = false, settled_ = false, used_ = false;
    int steer_ = 0, still_at_ = 0, hat_ = 0;
    int pedal_[3] = {0, 0, 0};
    uint64_t buttons_ = 0;
    int64_t still_since_ = 0;
};

// Whether the game is to see the wheel. wheel_mode "gamepad" never; "wheel", the test wheel (wheel_virtual)
// and a setup just finished count without waiting for it to be used.
inline bool Counts(std::string_view wheel_mode, bool used, bool test_wheel, bool setup_done) {
    return wheel_mode != "gamepad" && (used || test_wheel || setup_done || wheel_mode == "wheel");
}

// Whether a key in the wheel's section of wheel_profiles.ini means that someone set the wheel up. Answering no
// to the setup leaves a section too, with only these two.
inline bool SetUpKey(std::string_view key) { return key != "name" && key != "setup"; }

// Force feedback starts by pushing the wheel a little to find which way it turns, and a hand on the wheel can
// spoil that. So it starts as soon as the wheel is found, while the game is loading, except for a listed model
// nobody has set up: the game did not find those before, so it may only be plugged in. That one waits until it
// has been used and is held still, outside the driving.
inline bool FeedbackAtOnce(bool test_wheel, bool setup_done, bool own_profile, bool listed) {
    return test_wheel || setup_done || own_profile || !listed;
}

// The game builds its force feedback for a wheel only when it looks at the controllers: once while it starts, and
// again when it is told that the devices changed. A wheel that counts only later has to tell it so, or the game never
// asks for a single force. Once per input frame: true when the game is to be told. `arrivals` counts the times a wheel
// came into use; `present`: the game sees one now; `ready`: the game's force feedback has been started.
class GameLook {
public:
    bool Again(uint32_t arrivals, bool present, bool ready) {
        if (!ready || !present || arrivals == seen_) return false;
        seen_ = arrivals;
        return true;
    }

private:
    uint32_t seen_ = 0;
};

// Which of two used controllers drives (wheel_mode auto). Judged by what the wheel does, not where it is.
class Handover {
public:
    // At every switch, and when the wheel comes into use.
    void Switched(float steer, float throttle, float brake, int64_t now_ms) {
        steer_ = last_steer_ = steer;
        throttle_ = last_throttle_ = throttle;
        brake_ = last_brake_ = brake;
        moved_at_ = now_ms - kQuietMs;
    }
    // Once per poll, before the two questions.
    void Feed(float steer, float throttle, float brake, int64_t now_ms) {
        if (std::fabs(steer - last_steer_) > 0.03f || std::fabs(throttle - last_throttle_) > 0.05f ||
            std::fabs(brake - last_brake_) > 0.05f) {
            moved_at_ = now_ms;
            last_steer_ = steer;
            last_throttle_ = throttle;
            last_brake_ = brake;
        }
    }
    // While the wheel drives: is someone still on it? A gamepad may take over only when not.
    bool Busy(int64_t now_ms) const { return now_ms - moved_at_ < kQuietMs; }
    // The same for a pedal held steady: further down than it was at the switch.
    bool PedalDown(float throttle, float brake) const { return throttle - throttle_ > 0.2f || brake - brake_ > 0.2f; }
    // While the gamepad drives: has the wheel changed enough since the switch to take over?
    bool Claimed(float steer, float throttle, float brake) const {
        return std::fabs(steer - steer_) > 0.15f || std::fabs(throttle - throttle_) > 0.2f ||
               std::fabs(brake - brake_) > 0.2f;
    }

    static constexpr int64_t kQuietMs = 1000;

private:
    float steer_ = 0, throttle_ = 0, brake_ = 0;
    float last_steer_ = 0, last_throttle_ = 0, last_brake_ = 0;
    int64_t moved_at_ = 0;
};

// Whether the game is told that the controller is a wheel. It reads a wheel through other paths than a pad: no dead
// zone on the steering, another curve. So while the gamepad drives it is told it has a pad. Its force feedback set-up
// asks the same question, and has to find the wheel whoever drives.
inline bool GameSeesWheel(bool drives, bool setting_up_feedback) { return drives || setting_up_feedback; }

// The game takes a dead zone off what it reads as a pad's stick. It reads a wheel's steering through its own path,
// which takes none (sub_822A2988: a pad type 4 with a force feedback device), and a lift there would leave nothing
// between a little left and a little right of the middle.
inline float SteeringLift(float dead_zone, bool game_reads_wheel) { return game_reads_wheel ? 0.0f : dead_zone; }

// The pedals. The game takes a dead zone off them on both paths, `game_zone` of the travel (a fifth, kept in data that
// is read each time), and its pad path takes a twentieth off a trigger before that. A pedal needs only enough for one
// that does not quite come back: past that, the game's value rises evenly from nothing to full. The vehicle's own
// pedal curve follows, as it does for a trigger.
inline constexpr float kPedalRest = 0.05f;                         // of the pedal's travel
inline constexpr float kTriggerReadZone = 0.05f;                   // the pad path's first zone, at the read
inline constexpr float kWheelPathByte = 63000.0f / (256.0f * 255.0f);  // the wheel path reads trigger x 256 / 63000

// `v`: the pedal, 0..1. The result is what the guest's trigger has to be.
inline float PedalLift(float v, float game_zone, bool game_reads_wheel) {
    if (v <= kPedalRest) return 0.0f;
    if (v >= 1.0f) return 1.0f;
    if (!(game_zone >= 0.0f && game_zone <= 0.6f)) game_zone = 0.2f;
    const float after = game_zone + (1.0f - game_zone) * (v - kPedalRest) / (1.0f - kPedalRest);
    return game_reads_wheel ? after * kWheelPathByte : kTriggerReadZone + (1.0f - kTriggerReadZone) * after;
}

// A pedal that rests further off than the play above (a load cell that drifts, a worn one, a rest the setup read wrong)
// would hold the brake or the gas on. The lowest it has been seen is taken for its rest, up to kMostOff: a pedal that
// is down when the wheel appears reads short until it has been let go once.
class PedalZero {
public:
    static constexpr float kMostOff = 0.3f;

    // v: the pedal, 0..1 from the rest the profile has or that was read when the wheel was opened.
    float Apply(float v) {
        low_ = v < low_ ? (v > 0.0f ? v : 0.0f) : low_;
        const float zero = low_ < kMostOff ? low_ : kMostOff;
        return v <= zero ? 0.0f : (v - zero) / (1.0f - zero);
    }

private:
    float low_ = 1.0f;
};

// An H-shifter's R. The game has no press that selects reverse: from a standstill the brake drives backwards, and while
// the car backs the gas brakes. So with the lever in R, from the moment the car has (nearly) stood still, the two are
// exchanged: gas drives backwards, the brake brakes.
//
// In R the brake is taken off the gas before it is sent, so that with both pedals down the brake wins.
//
// The lever taken out of R while the car still backs leaves the game where its brake input drives on backwards. Until
// the car goes forwards, or stands with the brake pedal up, the car is braked through the gas input while it backs, by
// whichever pedal is pressed harder. While it stands the brake pedal is taken off the gas and reaches the game as
// nothing. So a press meant to stop the car does not start it backwards again, also when the car rocks back after
// stopping. Where the car never backed in R, both pedals are the game's own as soon as the lever leaves it.
//
// Which way the car moves is taken from the car itself. The gear the game shows is no guide: it reads 1st while the car
// rolls backwards with neither pedal down.
class LeverReverse {
public:
    static constexpr float kStill = 1.0f;  // m/s

    // forward: the car's speed along its own length, m/s, below 0 while it backs. fresh: it is current.
    void Apply(bool lever_r, bool fresh, float forward, float* throttle, float* brake) {
        if (!fresh) return;
        const bool still = forward >= -kStill && forward <= kStill;
        if (!lever_r) {
            Leave(forward, throttle, brake);
            return;
        }
        if (forward <= kStill) on_ = true;
        if (!on_) return;
        if (forward < -kBacked) backed_ = true;
        const float gas = *throttle, stop = *brake;
        if (still) {
            // Standing: what the brake pedal sends would drive the car one way or the other, so it sends nothing.
            *throttle = 0.0f;
            *brake = Less(gas, stop);
        } else if (forward < 0.0f) {
            *throttle = stop;
            *brake = Less(gas, stop);
        } else {
            *throttle = 0.0f;  // rolling forwards: the brake brakes, the gas waits for it to stop
        }
    }

private:
    static constexpr float kLetGo = 0.02f;
    static constexpr float kBacked = 0.5f;  // m/s backwards in R that counts as having reversed

    static float Less(float gas, float brake) { return gas > brake ? gas - brake : 0.0f; }

    void Leave(float forward, float* throttle, float* brake) {
        if (!on_) return;
        if (forward < -kStill) {
            backed_ = true;
            *throttle = *throttle > *brake ? *throttle : *brake;
            *brake = 0.0f;
        } else if (!backed_ || forward > kStill || *brake <= kLetGo) {
            on_ = backed_ = false;
        } else {
            *throttle = Less(*throttle, *brake);
            *brake = 0.0f;
        }
    }

    bool on_ = false;      // the pedals have been exchanged, and the game's own have not come back yet
    bool backed_ = false;  // and the car has driven backwards since
};

// One analog axis as the guest is given it: nothing below the noise, and past it lifted over the game's dead zone.
inline float Lift(float v, float noise, float dead_zone) {
    const float a = v < 0.0f ? -v : v;
    if (a <= noise) return 0.0f;
    if (dead_zone <= 0.0f) return v;
    const float o = dead_zone + (1.0f - dead_zone) * a;
    return v < 0.0f ? -o : o;
}

}  // namespace larecomp::wheel::use

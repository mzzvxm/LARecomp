#pragma once
//
// The parts of force feedback that need no device: finding which way a force turns the wheel, and what to tell
// the player about it. wheel_ffb.cpp drives them; wheel_ffb_test.cpp does it with a made-up wheel.
//

#include <cmath>
#include <cstdint>

namespace larecomp::wheel::ffb {

// A ladder of nudges, the gentlest first: a strong direct-drive wheel moves a lot on 4%, a geared one may need far
// more to overcome its friction. What keeps them safe: a push ends the moment the wheel has clearly moved, the
// device itself ends one after kNudgeLimitMs, none starts unless the car stands still and the wheel is still, and a
// direction counts only when a push the other way agrees. The two strongest are for geared and belt wheels alone.
inline constexpr int kPushes[] = {4, 10, 18, 25, 32};  // percent of full force
inline constexpr int kPushCount = int(sizeof(kPushes) / sizeof(kPushes[0]));
inline constexpr int kGentlePushCount = 3;  // every other wheel, known or not, ends at 18%
inline constexpr float kSeen = 0.006f;      // of half the travel: enough to tell, at the end of a push
inline constexpr float kClearly = 0.02f;    // enough to end the push at once
inline constexpr float kStillNoise = 600.0f / 32767.0f;  // what still counts as holding still, as in the setup
inline constexpr int64_t kPushMs = 300;
inline constexpr int64_t kNudgeLimitMs = 400;  // the effect's own duration
inline constexpr int64_t kGapMs = 100;         // a longer pause between ticks spoils a push under way
inline constexpr int64_t kFirstStillMs = 700, kStillMs = 500;
inline constexpr int64_t kGiveUpMs = 15000;  // a wheel that is never still: the direction stays unknown
inline constexpr int kDefaultStrength = 70;

// Geared and belt wheels, which may need more than 18% to move at all. Anything with a direct drive must not be here.
inline bool NeedsStrongNudge(uint16_t vid, uint16_t pid) {
    if (vid == 0x046d) {
        switch (pid) {
            case 0xc294: case 0xc295: case 0xc298: case 0xc299: case 0xc29a: case 0xc29b:  // Driving Force to G27
            case 0xc24f: case 0xc260:                                                      // G29
            case 0xc262:                                                                   // G920
            case 0xc266: case 0xc267: case 0xc26e:                                         // G923
                return true;
        }
    }
    return vid == 0x044f && (pid == 0xb677 || pid == 0xb67f);  // T150, TMX
}

// The nudges follow wheel_ffb_strength below its default, down to half size; at 0 there are none. At the default and
// above they are full size: a geared wheel needs the top ones whole.
inline int NudgePercent(int step, int strength) {
    if (strength <= 0) return 0;
    const int s = strength < kDefaultStrength / 2 ? kDefaultStrength / 2
                  : strength > kDefaultStrength   ? kDefaultStrength
                                                  : strength;
    return (kPushes[step] * s + kDefaultStrength / 2) / kDefaultStrength;
}

class Calibration {
public:
    // kLater: no nudge may be given now. The check waits, and the centring and damping need not wait with it.
    enum class Result { kRunning, kFound, kUnknown, kLater };
    struct Out {
        Result result = Result::kRunning;
        bool set = false;  // send `percent` now (0 ends the push); negative pushes the other way
        int percent = 0;
    };

    // strong: the wheel is in NeedsStrongNudge.
    void Start(int64_t now_ms, float pos, bool strong, int strength) {
        *this = Calibration();
        last_ = since_ = now_ms;
        pos0_ = low_ = high_ = pos;
        pushes_ = strong ? kPushCount : kGentlePushCount;
        strength_ = strength;
    }

    // Once per tick with where the wheel is, -1..1 over its own range. `allowed` is false while no nudge may be
    // given (the car moves, the gamepad drives, force feedback is off ...): a push under way ends at once and is
    // made again later.
    Out Tick(int64_t now_ms, float pos, bool allowed) {
        Out out;
        const int64_t gap = now_ms - last_;
        last_ = now_ms;
        if (strength_ <= 0) {
            out.result = Result::kUnknown;
            return out;
        }
        if (!allowed || (pushing_ && gap > kGapMs)) {
            out.set = pushing_;
            Rest(now_ms, pos);
            if (!allowed) out.result = Result::kLater;
            return out;
        }
        if (!pushing_) {
            waited_ += gap < kGapMs ? gap : kGapMs;
            if (std::fabs(pos - pos0_) > kStillNoise) Rest(now_ms, pos);  // being turned, or still swinging
            if (pos < low_) low_ = pos;
            if (pos > high_) high_ = pos;
            if (now_ms - since_ >= (step_ == 0 && first_ == 0 ? kFirstStillMs : kStillMs)) {
                pushing_ = true;
                since_ = now_ms;
                pos0_ = pos;
                out.set = true;
                out.percent = (first_ ? -first_way_ : 1) * NudgePercent(step_, strength_);
            } else if (waited_ >= kGiveUpMs) {
                out.result = Result::kUnknown;
            }
            return out;
        }
        // A wheel that shakes on its own has to move by more than it shakes.
        const float shake = high_ - low_;
        const float seen = shake * 1.5f > kSeen ? shake * 1.5f : kSeen;
        const float clearly = shake * 2 > kClearly ? shake * 2 : kClearly;
        const float moved = pos - pos0_;
        const bool over = now_ms - since_ >= kPushMs;
        if (std::fabs(moved) < clearly && !over) return out;
        out.set = true;  // the push is over
        if (std::fabs(moved) >= seen) {
            const int way = moved > 0 ? 1 : -1;
            if (first_ == 0) {  // one push is not enough: now one the other way
                first_ = 1;
                first_way_ = 1;
                first_sign_ = way;
                Rest(now_ms, pos);
            } else if (way == -first_sign_) {
                sign_ = first_sign_;
                out.result = Result::kFound;
                pushing_ = false;
            } else {
                disagreed_ = true;
                out.result = Result::kUnknown;
                pushing_ = false;
            }
        } else if (++step_ >= pushes_) {
            --step_;
            out.result = Result::kUnknown;
            pushing_ = false;
        } else {
            Rest(now_ms, pos);
        }
        return out;
    }

    int sign() const { return sign_; }  // 0 until found
    int step() const { return step_; }  // of the push under way or last made
    bool disagreed() const { return disagreed_; }  // the two pushes did not agree: worth trying again later

private:
    void Rest(int64_t now_ms, float pos) {
        pushing_ = false;
        since_ = now_ms;
        pos0_ = low_ = high_ = pos;
    }

    int64_t last_ = 0, since_ = 0, waited_ = 0;
    float pos0_ = 0.0f, low_ = 0.0f, high_ = 0.0f;  // low_ and high_: what it read while still
    int step_ = 0, sign_ = 0, strength_ = 0, pushes_ = 0;
    int first_ = 0, first_way_ = 1, first_sign_ = 0;  // the push that still needs its opposite to agree
    bool pushing_ = false, disagreed_ = false;
};

// The constant force in device units. A sign of 0 (direction unknown) gives no force at all: a push the wrong way
// is the one thing that could work against the driver.
inline int ConstantOut(float level, int strength, int sign, int full) {
    return static_cast<int>(std::lround(level * (strength / 100.0f) * sign * full));
}

// What became of force feedback, for the test page of the wheel setup.
enum class Report : uint8_t {
    kNotStarted,
    kChecking,
    kWorking,
    kCentringOnly,  // direction unknown: the spring and damper play, the game's pushes do not
    kNoDirection,   // direction unknown and the wheel plays no spring of its own: nothing plays
    kBusy,          // the wheel could not be taken for force feedback
    kNoDevice,      // the system lists no force feedback for this wheel
    kNoConstant,    // the wheel cannot play the one force this needs
    kStopped,       // an emergency stop: the wheel is opened afresh when the setup closes
    kNotHere,       // not Windows
    kPanic,         // wheel_ffb_panic
};

inline Report ReportArmed(bool native_spring, int sign) {
    if (sign != 0) return Report::kWorking;
    return native_spring ? Report::kCentringOnly : Report::kNoDirection;
}

// One plain line, or two. `enabled`, `strength` and `centring` are the wheel_ffb, wheel_ffb_strength and
// wheel_ffb_centering settings.
inline const char* ReportText(Report report, bool enabled, int strength = kDefaultStrength, int centring = 40) {
    if (!enabled) return "Force feedback is turned off in the settings.";
    if (strength <= 0 && (report == Report::kWorking || report == Report::kCentringOnly || report == Report::kNoDirection)) {
        return "Force feedback strength is 0 in the settings.";
    }
    if (report == Report::kCentringOnly && centring <= 0) report = Report::kNoDirection;
    switch (report) {
        case Report::kNotStarted: return "Force feedback has not started yet.";
        case Report::kChecking:
            return "Force feedback is still being checked. When you close this window, stop the car and let go of the wheel.";
        case Report::kWorking: return "Force feedback works.";
        case Report::kCentringOnly:
            return "Force feedback: centering only. The game couldn't tell which way the wheel turns. To try again, "
                   "close this window, stop the car and let go of the wheel.";
        case Report::kNoDirection:
            return "Force feedback is off. The game couldn't tell which way the wheel turns. To try again, close this "
                   "window, stop the car and let go of the wheel.";
        case Report::kBusy:
            return "Force feedback is off. Another program may be holding the wheel. Close it, then restart the game.";
        case Report::kNoDevice:
            return "Force feedback is off. Your computer shows none for this wheel. Check the wheel's driver.";
        case Report::kNoConstant: return "Force feedback is off. This wheel can't play the forces the game needs.";
        case Report::kStopped: return "Force feedback stopped after a problem. Close this window, and it tries again.";
        case Report::kPanic: return "Force feedback is off: the emergency stop setting was used. Turn it off, then close this window.";
        case Report::kNotHere: return "Force feedback works on Windows only.";
    }
    return "";
}

}  // namespace larecomp::wheel::ffb

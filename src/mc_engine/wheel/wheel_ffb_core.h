#pragma once
//
// The parts of force feedback that need no device: finding which way a force turns the wheel, and what to tell
// the player about it. wheel_ffb.cpp drives them; wheel_ffb_test.cpp does it with a made-up wheel.
//

#include <cmath>
#include <cstdint>

namespace larecomp::wheel::ffb {

// A ladder of nudges, the gentlest first: a strong direct-drive wheel moves a lot on 4%, a geared one may need far
// more to overcome its friction. What keeps the upper steps safe: a push ends the moment the wheel has clearly
// moved, so a free wheel is never pushed for long by more than it takes to move it, and no push starts until the
// wheel has been still, so a hand that is turning it is not mistaken for the force.
inline constexpr int kPushes[] = {4, 10, 18, 25, 32};  // percent of full force
inline constexpr int kPushCount = int(sizeof(kPushes) / sizeof(kPushes[0]));
inline constexpr float kSeen = 0.006f;      // of half the travel: enough to tell, at the end of a push
inline constexpr float kClearly = 0.02f;    // enough to end the push at once
inline constexpr int64_t kPushMs = 300;
inline constexpr int64_t kFirstStillMs = 700, kStillMs = 500;
inline constexpr int64_t kGiveUpMs = 15000;  // a wheel that is never still: the direction stays unknown

class Calibration {
public:
    enum class Result { kRunning, kFound, kUnknown };
    struct Out {
        Result result = Result::kRunning;
        bool set = false;  // send `percent` now (0 ends the push)
        int percent = 0;
    };

    void Start(int64_t now_ms, float pos) {
        *this = Calibration();
        started_ = since_ = now_ms;
        pos0_ = pos;
    }

    // Once per tick with where the wheel is, -1..1 over its own range.
    Out Tick(int64_t now_ms, float pos) {
        Out out;
        const float moved = pos - pos0_;
        if (!pushing_) {
            if (std::fabs(moved) > kSeen) {  // being turned, or still swinging
                since_ = now_ms;
                pos0_ = pos;
            }
            if (now_ms - since_ >= (step_ == 0 ? kFirstStillMs : kStillMs)) {
                pushing_ = true;
                since_ = now_ms;
                pos0_ = pos;
                out.set = true;
                out.percent = kPushes[step_];
            } else if (now_ms - started_ >= kGiveUpMs) {
                out.result = Result::kUnknown;
            }
            return out;
        }
        const bool over = now_ms - since_ >= kPushMs;
        if (std::fabs(moved) < kClearly && !over) return out;
        out.set = true;  // the push is over
        if (std::fabs(moved) >= kSeen) {
            sign_ = moved > 0 ? 1 : -1;
            out.result = Result::kFound;
        } else if (++step_ >= kPushCount) {
            --step_;
            out.result = Result::kUnknown;
        } else {
            pushing_ = false;
            since_ = now_ms;
            pos0_ = pos;
        }
        return out;
    }

    int sign() const { return sign_; }  // 0 until found
    int step() const { return step_; }  // of the push under way or last made

private:
    int64_t started_ = 0, since_ = 0;
    float pos0_ = 0.0f;
    int step_ = 0, sign_ = 0;
    bool pushing_ = false;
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
    kStopped,       // an emergency stop
    kNotHere,       // not Windows
};

inline Report ReportArmed(bool native_spring, int sign) {
    if (sign != 0) return Report::kWorking;
    return native_spring ? Report::kCentringOnly : Report::kNoDirection;
}

// One plain line, or two. `enabled` is the wheel_ffb setting.
inline const char* ReportText(Report report, bool enabled) {
    if (!enabled) return "Force feedback is turned off in the settings.";
    switch (report) {
        case Report::kNotStarted: return "Force feedback has not started yet.";
        case Report::kChecking:
            return "Force feedback was still being checked. Let go of the wheel when you close this window.";
        case Report::kWorking: return "Force feedback works.";
        case Report::kCentringOnly:
            return "Force feedback: centering only. The game couldn't tell which way the wheel turns. Let go of the "
                   "wheel when you close this window, and it tries again.";
        case Report::kNoDirection:
            return "Force feedback is off. The game couldn't tell which way the wheel turns. Let go of the wheel when "
                   "you close this window, and it tries again.";
        case Report::kBusy:
            return "Force feedback is off. Another program may be holding the wheel. Close it, then restart the game.";
        case Report::kNoDevice:
            return "Force feedback is off. Your computer shows none for this wheel. Check the wheel's driver.";
        case Report::kNoConstant: return "Force feedback is off. This wheel can't play the forces the game needs.";
        case Report::kStopped: return "Force feedback stopped after a problem. Restart the game to try again.";
        case Report::kNotHere: return "Force feedback works on Windows only.";
    }
    return "";
}

}  // namespace larecomp::wheel::ffb

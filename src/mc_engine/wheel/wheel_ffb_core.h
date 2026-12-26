#pragma once
//
// The parts of force feedback that need no device: finding which way a force turns the wheel, and what to tell
// the player about it. wheel_ffb.cpp drives them; wheel_ffb_test.cpp does it with a made-up wheel.
//

#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace larecomp::wheel::ffb {

// A ladder of nudges, the gentlest first: a strong direct-drive wheel moves a lot on 4%, a geared one may need far
// more to overcome its friction. What keeps them safe: a push ends the moment the wheel has clearly moved, the
// device itself ends one after kNudgeLimitMs, none starts unless the car stands still and the wheel is still, and a
// direction counts only when a push the other way agrees, and a third the first way again. The two strongest are for geared and belt wheels alone.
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

// How long the device is told a test push lasts, in microseconds. A device that says it counts time in steps longer
// than the usual limit might round that limit down to nothing, so it gets one whole step, two seconds at most.
inline uint32_t NudgeDurationUs(uint32_t step_us) {
    const uint32_t usual = uint32_t(kNudgeLimitMs) * 1000;
    return step_us <= usual ? usual : step_us < 2000000 ? step_us : 2000000;
}

// Whether centring and damping are left to the wheel's own spring and damper. Otherwise they are made here and sent
// as constant force, which needs the measured direction. `choice` is wheel_ffb_spring; `silent` says the wheel moved
// for a constant force and not for its own spring.
inline bool CentringByWheel(bool has_spring, std::string_view choice, bool silent) {
    if (!has_spring || choice == "own") return false;
    return choice == "native" || !silent;
}

// The order in which to try the force-feedback entries the system lists with a wheel's ids: the one that is also
// where its steering is read comes first, the others keep their order. One wheel can be listed twice, and an entry can
// accept every effect and move nothing.
inline std::vector<int> EntryOrder(const std::vector<std::string>& entries, std::string_view steering) {
    const auto same = [steering](const std::string& a) {
        if (a.size() != steering.size() || a.empty()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(steering[i]))) {
                return false;
            }
        }
        return true;
    };
    std::vector<int> order;
    for (const bool first : {true, false}) {
        for (int i = 0; i < int(entries.size()); ++i) {
            if (same(entries[size_t(i)]) == first) order.push_back(i);
        }
    }
    return order;
}

// What follows a direction check that found nothing.
enum class Next {
    kReopen,  // no push moved the wheel: open the next entry (or the same one afresh, its motor told to switch on)
    kRetry,   // check again later
    kStop,    // no more checks: the usual direction stays
};

// `reopened`: how often the device has been opened again for this; `entries`: how many the system lists.
inline Next AfterNoDirection(bool unanswered, int reopened, int entries, int retries) {
    if (unanswered && reopened < (entries > 1 ? entries - 1 : 1)) return Next::kReopen;
    return retries > 0 ? Next::kRetry : Next::kStop;
}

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
        if (std::fabs(moved) >= seen) answered_ = true;
        const bool over = now_ms - since_ >= kPushMs;
        if (std::fabs(moved) < clearly && !over) return out;
        out.set = true;  // the push is over
        if (std::fabs(moved) >= seen) {
            const int way = moved > 0 ? 1 : -1;
            if (first_ == 0) {  // one push is not enough: now one the other way, then the first way once more
                first_ = 1;
                first_way_ = 1;
                first_sign_ = way;
                Rest(now_ms, pos);
            } else if (!second_ && way == -first_sign_) {
                second_ = true;
                first_way_ = -1;  // the next push goes the way of the first
                Rest(now_ms, pos);
            } else if (second_ && way == first_sign_) {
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
            unanswered_ = !answered_;
            out.result = Result::kUnknown;
            pushing_ = false;
        } else {
            Rest(now_ms, pos);
        }
        return out;
    }

    int sign() const { return sign_; }  // 0 until found
    int step() const { return step_; }  // of the push under way or last made
    bool disagreed() const { return disagreed_; }  // the pushes did not agree: worth trying again later
    bool unanswered() const { return unanswered_; }  // every push was made and none moved the wheel

private:
    void Rest(int64_t now_ms, float pos) {
        pushing_ = false;
        since_ = now_ms;
        pos0_ = low_ = high_ = pos;
    }

    int64_t last_ = 0, since_ = 0, waited_ = 0;
    float pos0_ = 0.0f, low_ = 0.0f, high_ = 0.0f;  // low_ and high_: what it read while still
    int step_ = 0, sign_ = 0, strength_ = 0, pushes_ = 0;
    int first_ = 0, first_way_ = 1, first_sign_ = 0;  // the push the others still have to agree with
    bool second_ = false, pushing_ = false, disagreed_ = false, answered_ = false, unanswered_ = false;
};

// Whether the wheel's own spring moves it, asked only of a wheel that a constant force has just moved. The spring is
// centred well to one side of where the wheel is, so it pulls towards that point whatever the direction of a constant
// force, with no more than `percent` of full force. A push that moves nothing is made once more to the other side.
class SpringCheck {
public:
    enum class Result { kRunning, kAnswers, kSilent, kUnknown, kLater };
    struct Out {
        Result result = Result::kRunning;
        bool set = false;     // play `percent` and `target` now; 0 percent ends the push
        int percent = 0;
        float target = 0.0f;  // where the spring is centred, -1..1 over the wheel's own range
    };
    static constexpr float kAway = 0.4f;

    void Start(int64_t now_ms, float pos, int percent) {
        *this = SpringCheck();
        last_ = since_ = now_ms;
        pos0_ = pos;
        percent_ = percent;
    }

    Out Tick(int64_t now_ms, float pos, bool allowed) {
        Out out;
        const int64_t gap = now_ms - last_;
        last_ = now_ms;
        if (percent_ <= 0) {
            out.result = Result::kUnknown;
            return out;
        }
        if (!allowed || (pushing_ && gap > kGapMs)) {
            out.set = pushing_;
            pushing_ = false;
            since_ = now_ms;
            pos0_ = pos;
            if (!allowed) out.result = Result::kLater;
            return out;
        }
        const float moved = std::fabs(pos - pos0_);
        if (!pushing_) {
            waited_ += gap < kGapMs ? gap : kGapMs;
            if (moved > kStillNoise) {
                since_ = now_ms;
                pos0_ = pos;
            }
            if (now_ms - since_ >= kStillMs) {
                pushing_ = true;
                since_ = now_ms;
                pos0_ = pos;
                const float way = made_ ? -kAway : kAway;
                out.target = std::fabs(pos + way) > 0.9f ? pos - way : pos + way;
                out.set = true;
                out.percent = percent_;
            } else if (waited_ >= kGiveUpMs) {
                out.result = Result::kUnknown;
            }
            return out;
        }
        if (moved < kClearly && now_ms - since_ < kPushMs) return out;
        out.set = true;  // the push is over
        pushing_ = false;
        since_ = now_ms;
        pos0_ = pos;
        if (moved >= kSeen) {
            out.result = Result::kAnswers;
        } else if (++made_ >= 2) {
            out.result = Result::kSilent;
        }
        return out;
    }

private:
    int64_t last_ = 0, since_ = 0, waited_ = 0;
    float pos0_ = 0.0f;
    int percent_ = 0, made_ = 0;
    bool pushing_ = false;
};

// The direction used when the check can't tell. DirectInput says which way a force comes FROM, so a positive one
// turns the wheel towards negative: "inverted" in our words is what a wheel that follows it does.
inline constexpr int kUsualSign = -1;

// The game's pushes come in gently on a wheel that has just been opened: nothing is known yet about how strong it
// is or how high the settings were left. They reach full after this much time with a push under way.
class SoftStart {
public:
    static constexpr float kSeconds = 10.0f;

    float Apply(float level, float dt) {
        if (std::fabs(level) > 0.02f) done_ = std::fmin(1.0f, done_ + dt / kSeconds);
        return done_;
    }

private:
    float done_ = 0.0f;
};

// A push the wrong way round feeds itself: the game pushes back towards the middle, the wheel goes the other way, to
// full lock. Two things give it away, both only while a force of ours was really on the wheel:
//  - fast: the wheel goes from near the middle to the stop in under a second, at road speed, the game pushing towards
//    the middle all the way, and stays there. These are counted (Often).
//  - slow: the wheel sits at the stop for a second while the game pushes back, however it got there. A driver holding
//    lock looks the same (a donut, a U-turn), so this one is never counted, and it is not used at all on a direction
//    that was measured on this wheel.
// Either way the game's pushes are held low (Cap) until the wheel comes back from the stop. A driver yanking the wheel
// over looks like the fast one, so one of them proves nothing: the caller only gives up after several close together.
class Runaway {
public:
    static constexpr float kNear = 0.35f, kLock = 0.95f, kBack = 0.6f, kPull = 0.15f, kAway = 0.05f;
    static constexpr float kRoadSpeed = 11.0f;  // m/s
    static constexpr int64_t kTravelMs = 1000, kHoldMs = 200, kCutMs = 1000, kStallMs = 1000;
    static constexpr int kMany = 6;
    static constexpr int64_t kManyMs = 30000;

    // level: the game's push before the direction is applied, positive towards positive steering. pos: -1..1.
    // applied: that push is reaching the wheel. slow: the slow rule counts too. True while the pushes must stay low.
    bool Feed(int64_t now_ms, float level, float pos, float speed_ms, bool applied = true, bool slow = true) {
        const float out = std::fabs(pos);
        if (cut_) {
            if (out <= kBack && now_ms - cut_at_ >= kCutMs) cut_ = false;
            return cut_;
        }
        const int side = pos < 0.0f ? -1 : 1;
        const float away = level * side;  // above 0: the game pushes away from the middle
        const bool back = applied && away <= -kPull;
        if (out < kLock || !back || !slow) {
            stall_ = -1;
        } else if (stall_ < 0) {
            stall_ = now_ms;
        } else if (now_ms - stall_ >= kStallMs) {
            return Cut(now_ms);
        }
        if (out <= kNear) {
            armed_ = true;
            left_ = now_ms;
            far_ = out;
            side_ = 0;
            held_ = -1;
            return false;
        }
        if (side_ == 0) side_ = side;
        if (side != side_ || speed_ms < kRoadSpeed || away > kAway || out < far_ - 0.05f) armed_ = false;
        far_ = std::fmax(far_, out);
        if (!armed_) return false;
        if (out < kLock) {
            if (now_ms - left_ > kTravelMs) armed_ = false;
            return false;
        }
        if (!back) {
            held_ = -1;
            return false;
        }
        if (held_ < 0) {
            if (now_ms - left_ > kTravelMs) armed_ = false;
            held_ = now_ms;
            return false;
        }
        if (now_ms - held_ >= kHoldMs) {
            at_[trips_ % kMany] = now_ms;
            ++trips_;
            return Cut(now_ms);
        }
        return false;
    }

    int trips() const { return trips_; }
    // The last kMany fast trips came within kManyMs.
    bool Often(int64_t now_ms) const { return trips_ >= kMany && now_ms - at_[trips_ % kMany] <= kManyMs; }

private:
    bool Cut(int64_t now_ms) {
        cut_ = true;
        cut_at_ = now_ms;
        armed_ = false;
        stall_ = -1;
        return true;
    }

    int64_t left_ = 0, held_ = -1, stall_ = -1, cut_at_ = 0;
    int64_t at_[kMany] = {};
    float far_ = 0.0f;
    int side_ = 0, trips_ = 0;
    bool armed_ = false, cut_ = false;
};

// The most the game's forces may reach, as a share of the wheel's full force. Hands that are holding against a push
// must not suddenly meet nothing, so a runaway never takes it away: it is brought down to kLow, weak enough to
// overpower, over kSeconds, and back up the same way. Only pushes that are off for good go to nothing.
class Cap {
public:
    static constexpr float kLow = 0.18f, kSeconds = 0.25f;

    float Apply(bool low, bool off, float dt) {
        const float to = off ? 0.0f : low ? kLow : 1.0f;
        const float step = (1.0f - kLow) * dt / kSeconds;
        at_ += std::fmax(-step, std::fmin(step, to - at_));
        return at_;
    }

private:
    float at_ = 1.0f;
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
    kAssumed,       // the check could not tell: the usual direction is used
    kRunaway,       // the wheel ran to full lock: the game's pushes are off
    kNoAnswer,      // no test push moved the wheel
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
    if (strength <= 0 && (report == Report::kWorking || report == Report::kAssumed || report == Report::kCentringOnly ||
                          report == Report::kNoDirection || report == Report::kNoAnswer)) {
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
        case Report::kNoAnswer:
            return "The wheel doesn't answer. Check that force feedback is on in the wheel's own software, or set FORCE "
                   "DIRECTION in the launcher. To try again, close this window, stop the car and let go of the wheel.";
        case Report::kStopped: return "Force feedback stopped after a problem. Close this window, and it tries again.";
        case Report::kPanic: return "Force feedback is off: the emergency stop setting was used. Turn it off, then close this window.";
        case Report::kNotHere: return "Force feedback works on Windows only.";
        case Report::kAssumed:
            return "Force feedback works. The game couldn't check the wheel's direction and uses the usual one. If the "
                   "wheel pushes the wrong way, set FORCE DIRECTION in the launcher to NORMAL.";
        case Report::kRunaway:
            return "The wheel ran to full lock, so the game's pushes are off. Check FORCE DIRECTION in the launcher, "
                   "then restart the game.";
    }
    return "";
}

}  // namespace larecomp::wheel::ffb

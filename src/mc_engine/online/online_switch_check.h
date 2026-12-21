#pragma once
// The SYSTEM LINK toggle / F4 overlay online-switch version check: on a cold
// range cache it runs one query off the UI/guest thread and is polled from the
// tick until it answers or its time limit passes. Pure (standard library only):
// the host test drives the fake relay query through the same state machine.
#include <cstdint>
#include <mutex>

#include "online_preflight.h"

namespace larecomp::online_version {

enum class SwitchOutcome {
    kIdle,      // no check running
    kPending,   // waiting for the background query
    kAllow,     // compatible/fits (or a cache hit that already allowed)
    kRefuse,    // the relay refuses this game version; switch stays off
    kTimeout,   // no answer within the limit: treat like an old relay and allow
};

struct SwitchPoll {
    SwitchOutcome outcome = SwitchOutcome::kIdle;
    const char* reason = nullptr;
    const char* message = nullptr;
};

// The rule from a check's outcome to what the caller does: switch on, stay
// off, or stay off and show the shared version words.
struct SwitchAction {
    bool switch_on = false;
    bool show_words = false;
};

inline constexpr SwitchAction ActionForOutcome(SwitchOutcome outcome) {
    switch (outcome) {
    case SwitchOutcome::kAllow:
    case SwitchOutcome::kTimeout: return SwitchAction{true, false};
    case SwitchOutcome::kRefuse:  return SwitchAction{false, true};
    case SwitchOutcome::kIdle:
    case SwitchOutcome::kPending: break;
    }
    return SwitchAction{false, false};
}

// The change-function rule for mcla_online_enable when the overlay (F4) writes
// it: ignore this file's own guarded write (including its nested callback),
// cancel a pending check on a real off without sending an off request, and
// treat a real on as the one to check and request.
enum class OnlineCvarAction { kIgnore, kCancelPendingOff, kOff, kOn };
struct OnlineCvarDecision {
    OnlineCvarAction action = OnlineCvarAction::kIgnore;
    bool clear_reset = false;
};
inline constexpr OnlineCvarDecision DecideOnlineCvarChange(bool writing, bool reset_pending, bool value_on,
                                                            bool check_pending) {
    if (writing) return OnlineCvarDecision{OnlineCvarAction::kIgnore, !value_on};
    if (!value_on && reset_pending) return OnlineCvarDecision{OnlineCvarAction::kIgnore, true};
    if (!value_on)
        return OnlineCvarDecision{check_pending ? OnlineCvarAction::kCancelPendingOff : OnlineCvarAction::kOff,
                                  false};
    return OnlineCvarDecision{OnlineCvarAction::kOn, false};
}

class OnlineSwitchCheck {
public:
    // Starts a check and returns its generation. A new Begin supersedes any
    // older background query (the old generation's Finish is ignored).
    uint64_t Begin(int64_t now_ms, int64_t limit_ms) {
        std::lock_guard<std::mutex> lk(mutex_);
        active_ = true;
        done_ = false;
        refused_ = false;
        reason_ = nullptr;
        message_ = nullptr;
        deadline_ms_ = now_ms + limit_ms;
        return ++generation_;
    }

    // Called from the background query; false when this generation was
    // superseded, timed out or cancelled.
    bool Finish(uint64_t generation, const Range& range) {
        const PreflightResult refusal = PreflightForRange(range);
        std::lock_guard<std::mutex> lk(mutex_);
        if (!active_ || generation != generation_ || done_) return false;
        done_ = true;
        refused_ = refusal.reason != nullptr;
        reason_ = refusal.reason;
        message_ = refusal.message;
        return true;
    }

    // Called from the guest/UI tick.
    SwitchPoll Poll(int64_t now_ms) {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!active_) return SwitchPoll{SwitchOutcome::kIdle, nullptr, nullptr};
        // The time limit wins even if a late answer already arrived.
        if (now_ms > deadline_ms_) {
            active_ = false;
            return SwitchPoll{SwitchOutcome::kTimeout, nullptr, nullptr};
        }
        if (done_) {
            active_ = false;
            if (refused_) return SwitchPoll{SwitchOutcome::kRefuse, reason_, message_};
            return SwitchPoll{SwitchOutcome::kAllow, nullptr, nullptr};
        }
        return SwitchPoll{SwitchOutcome::kPending, nullptr, nullptr};
    }

    void Cancel() {
        std::lock_guard<std::mutex> lk(mutex_);
        active_ = false;
        done_ = false;
        ++generation_;
    }

    bool checking() const {
        std::lock_guard<std::mutex> lk(mutex_);
        return active_;
    }

private:
    mutable std::mutex mutex_;
    bool active_ = false;
    bool done_ = false;
    bool refused_ = false;
    const char* reason_ = nullptr;
    const char* message_ = nullptr;
    int64_t deadline_ms_ = 0;
    uint64_t generation_ = 0;
};

}  // namespace larecomp::online_version

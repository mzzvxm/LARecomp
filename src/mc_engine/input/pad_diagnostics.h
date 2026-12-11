#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace larecomp::pad_diagnostics {

using Sticks = std::array<int16_t, 4>;

struct Snapshot {
    uint64_t writes_started = 0, writes_completed = 0, write_failures = 0;
    uint64_t syscall_total_us = 0, syscall_max_us = 0, syscall_over_10ms = 0;
    uint64_t completion_total_us = 0, completion_max_us = 0, completion_over_10ms = 0;
    uint64_t polls = 0, polls_user0 = 0, poll_failures = 0, longest_unchanged_us = 0;
    uint64_t rumble_requests = 0, rumble_user0 = 0;
    bool latest_sticks_valid = false;
    Sticks latest_sticks{};
    bool write_in_flight = false;
    uint64_t write_age_us = 0;
};

// All timestamps are monotonic microseconds. No clock or device access is performed here.
// The lock is only taken when the diagnostic is enabled; it is never held over I/O.
class Counters {
public:
    bool Enabled() const { return enabled_.load(std::memory_order_acquire); }
    void Enable(bool enabled) {
        if (Enabled() == enabled) return;
        std::lock_guard lock(mutex_);
        if (enabled_.load(std::memory_order_relaxed) == enabled) return;
        enabled_.store(false, std::memory_order_release);
        ++generation_;
        snapshot_ = {};
        have_sticks_ = false;
        write_start_us_ = 0;
        write_in_flight_ = false;
        enabled_.store(enabled, std::memory_order_release);
    }

    // The returned generation binds completion to the same enabled interval.
    uint64_t BeginWrite(uint64_t now_us) {
        if (!Enabled()) return 0;
        std::lock_guard lock(mutex_);
        if (!Enabled()) return 0;
        ++snapshot_.writes_started;
        write_start_us_ = now_us;
        write_in_flight_ = true;
        return generation_;
    }
    void EndWrite(uint64_t generation, uint64_t syscall_us, uint64_t completion_us, bool ok) {
        if (!generation || !Enabled()) return;
        std::lock_guard lock(mutex_);
        if (!Enabled() || generation != generation_) return;
        ++snapshot_.writes_completed;
        if (!ok) ++snapshot_.write_failures;
        AddDuration(syscall_us, snapshot_.syscall_total_us, snapshot_.syscall_max_us, snapshot_.syscall_over_10ms);
        AddDuration(completion_us, snapshot_.completion_total_us, snapshot_.completion_max_us,
                    snapshot_.completion_over_10ms);
        write_in_flight_ = false;
    }

    // A run extends only through successful calls observing the same four stick axes.
    // A missing/failed call breaks the run; no duration is inferred while no calls occur.
    void Poll(uint64_t now_us, uint32_t user, bool valid, const Sticks& sticks) {
        if (!Enabled()) return;
        std::lock_guard lock(mutex_);
        if (!Enabled()) return;
        ++snapshot_.polls;
        if (user != 0) return;
        ++snapshot_.polls_user0;
        snapshot_.latest_sticks_valid = valid;
        if (!valid) {
            ++snapshot_.poll_failures;
            have_sticks_ = false;
            return;
        }
        snapshot_.latest_sticks = sticks;
        if (!have_sticks_ || sticks != sticks_ || now_us < last_poll_us_) {
            sticks_ = sticks;
            run_start_us_ = now_us;
            have_sticks_ = true;
        }
        last_poll_us_ = now_us;
        const uint64_t duration = now_us - run_start_us_;
        if (duration > snapshot_.longest_unchanged_us) snapshot_.longest_unchanged_us = duration;
    }
    void RumbleRequest(uint32_t user) {
        if (!Enabled()) return;
        std::lock_guard lock(mutex_);
        if (Enabled()) {
            ++snapshot_.rumble_requests;
            if (user == 0) ++snapshot_.rumble_user0;
        }
    }

    Snapshot Take(uint64_t now_us) {
        std::lock_guard lock(mutex_);
        Snapshot result = snapshot_;
        result.write_in_flight = write_in_flight_;
        if (write_in_flight_ && now_us >= write_start_us_) result.write_age_us = now_us - write_start_us_;
        snapshot_ = {};
        return result;
    }

private:
    static void AddDuration(uint64_t value, uint64_t& total, uint64_t& maximum, uint64_t& over) {
        total += value;
        if (value > maximum) maximum = value;
        if (value > 10000) ++over;
    }
    std::atomic<bool> enabled_{false};
    std::mutex mutex_;
    uint64_t generation_ = 1;
    Snapshot snapshot_{};
    bool write_in_flight_ = false, have_sticks_ = false;
    uint64_t write_start_us_ = 0, last_poll_us_ = 0, run_start_us_ = 0;
    Sticks sticks_{};
};

inline Counters counters;
}  // namespace larecomp::pad_diagnostics

#pragma once
//
// When the identity worker runs its next pass. Normally that is what the last
// pass asked for (half of the relay's admission). A relay that restarted no
// longer knows the player, so the worker asks again at once when it hears that.
// A restart reaches every player in the same moment: each waits a random few
// seconds, and an answer that does not help makes the next one wait longer.
// No I/O and no clock of its own, so it has a host test.
//

#include <algorithm>
#include <chrono>

namespace larecomp::identity {

class Schedule {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds kSpreadMin{500};
    static constexpr std::chrono::milliseconds kSpreadMax{5000};
    static constexpr std::chrono::seconds kBackoffMax{300};
    // A "not verified" that was on its way while the proof landed.
    static constexpr std::chrono::seconds kInFlight{2};

    Clock::time_point Next() const { return retry_pending_ ? std::min(next_, retry_) : next_; }
    bool Due(Clock::time_point now) const { return now >= Next(); }

    // A pass ran; it asked to run again after `wait`.
    void Passed(Clock::time_point now, std::chrono::seconds wait, bool verified) {
        next_ = now + wait;
        retry_pending_ = false;
        if (verified) {
            admitted_ = true;
            verified_at_ = now;
        }
    }

    // The relay says it has not verified us. `random` in [0, 1] places the retry
    // inside the spread. Ignored until a pass has been verified on this server,
    // and while a retry is already waiting.
    void Lost(Clock::time_point now, double random) {
        if (!admitted_ || retry_pending_ || now - verified_at_ < kInFlight) return;
        auto wait = kSpreadMin + std::chrono::duration_cast<std::chrono::milliseconds>(
                                     (kSpreadMax - kSpreadMin) * std::clamp(random, 0.0, 1.0));
        if (retries_ > 0) {
            wait += std::min<std::chrono::milliseconds>(kBackoffMax, kSpreadMax * (1 << std::min(retries_, 6)));
        }
        retry_ = std::max(now, last_retry_) + wait;
        retry_pending_ = true;
    }

    // A pass is about to run; true when it is the retry.
    bool Starting(Clock::time_point now) {
        if (!retry_pending_ || now < retry_) return false;
        last_retry_ = now;
        ++retries_;
        return true;
    }

    // The relay knows us again: the next loss is retried at once.
    void Confirmed() {
        retry_pending_ = false;
        retries_ = 0;
        last_retry_ = {};
    }

    // Offline, or another server.
    void Reset() { *this = Schedule{}; }

private:
    Clock::time_point next_{};
    Clock::time_point retry_{};
    Clock::time_point last_retry_{};
    Clock::time_point verified_at_{};
    int retries_ = 0;
    bool retry_pending_ = false;
    bool admitted_ = false;
};

// When the worker asks the nick server about a verified nick though the ticket is still good for hours: once when the
// game goes online and every few hours after that, so that the player hears of a move to another PC while there is
// time to cancel it.
class LookTimer {
public:
    using Clock = Schedule::Clock;
    static constexpr std::chrono::hours kEvery{3};
    static constexpr std::chrono::minutes kRetry{10};

    bool Due(Clock::time_point now) const { return now >= next_; }
    void Asked(Clock::time_point now, bool answered) {
        next_ = now + (answered ? Clock::duration(kEvery) : Clock::duration(kRetry));
    }
    // Offline, another server, or the player pressed "Check again".
    void Reset() { next_ = {}; }

private:
    Clock::time_point next_{};
};

}  // namespace larecomp::identity

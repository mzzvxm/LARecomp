#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>

namespace larecomp::weather {

// The poller's mutex protects mode changes and admission of a fetch.
class PollWake {
public:
    bool SetEnabled(bool enabled) {
        if (stopped_ || enabled_ == enabled) return false;
        enabled_ = enabled;
        pending_ = enabled;
        if (enabled) ++enable_generation_;
        return true;
    }

    void Stop() { stopped_ = true; }

    template <typename ConditionVariable, typename Fetch, typename Publish>
    void Run(std::unique_lock<std::mutex>& lock, ConditionVariable& cv, Fetch fetch, Publish publish) {
        auto interval = kPollInterval;
        while (!stopped_) {
            if (enabled_) {
                cv.wait_for(lock, interval, [this] { return stopped_ || pending_ || !enabled_; });
            } else {
                cv.wait(lock, [this] { return stopped_ || pending_; });
            }
            if (stopped_ || !enabled_) continue;

            pending_ = false;
            const auto generation = enable_generation_;
            lock.unlock();
            auto result = fetch();
            lock.lock();

            // Publish under the same lock that admits enable and disable transitions.
            if (stopped_ || !enabled_ || generation != enable_generation_) continue;
            interval = result ? kPollInterval : kRetryInterval;
            if (result) publish(*result);
        }
    }

private:
    static constexpr std::chrono::minutes kPollInterval{60};
    static constexpr std::chrono::minutes kRetryInterval{5};
    std::uint64_t enable_generation_ = 0;
    bool enabled_ = false;
    bool pending_ = false;
    bool stopped_ = false;
};

}  // namespace larecomp::weather

#pragma once

#include <chrono>
#include <mutex>

namespace larecomp::weather {

// The poller's mutex protects mode changes and admission of a fetch.
class PollWake {
public:
    bool SetEnabled(bool enabled) {
        if (stopped_ || enabled_ == enabled) return false;
        enabled_ = enabled;
        pending_ = enabled;
        return true;
    }

    void Stop() { stopped_ = true; }

    template <typename ConditionVariable, typename Fetch>
    void Run(std::unique_lock<std::mutex>& lock, ConditionVariable& cv, Fetch fetch) {
        auto interval = kPollInterval;
        while (!stopped_) {
            if (enabled_) {
                cv.wait_for(lock, interval, [this] { return stopped_ || pending_ || !enabled_; });
            } else {
                cv.wait(lock, [this] { return stopped_ || pending_; });
            }
            if (stopped_ || !enabled_) continue;

            pending_ = false;
            lock.unlock();
            interval = fetch() ? kPollInterval : kRetryInterval;
            lock.lock();
        }
    }

private:
    static constexpr std::chrono::minutes kPollInterval{60};
    static constexpr std::chrono::minutes kRetryInterval{5};
    bool enabled_ = false;
    bool pending_ = false;
    bool stopped_ = false;
};

}  // namespace larecomp::weather

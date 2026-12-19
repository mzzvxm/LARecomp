#pragma once
//
// Limits on the time a crash report may take.
//
// Our report runs before the runtime's (crash_abort_chain.h), so a wait in ours holds back a report the runtime would have written: the log's
// sinks have a lock another thread can hold for good, and a symbol lookup can stall. RunWithin runs the whole report on a helper thread and waits
// for it a limited time, whatever it waits on; a report that did not finish is left behind and the crash goes on. TimeBudget is a time for the
// symbol lookups of one report: when it is spent, the frames still to come are written as bare addresses. Nothing here knows the game or the
// SDK, so a test program can run it. The helper cannot start while the crashing thread holds the loader lock (an abort inside a DLL's start-up
// or detach): the wait then ends after the limit, with nothing written, and the runtime's report still follows.
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <thread>

namespace larecomp::crash {

enum class RunResult {
    kDone,        // the work finished within the limit
    kTimedOut,    // it did not: it goes on in the background, and what it holds stays held
    kNotStarted,  // an allocation or the thread failed: the work did not run, and the caller decides what can be written without a wait
};

// Runs `work` on a helper thread and waits for it at most `limit`. Every allocation is inside the try: nothing escapes to the caller.
template <typename Work>
RunResult RunWithin(std::chrono::milliseconds limit, Work work) {
    struct State {
        std::mutex mutex;
        std::condition_variable done_cv;
        bool done = false;
    };
    std::shared_ptr<State> state;
    try {
        state = std::make_shared<State>();
        std::thread([state, work]() mutable {
            try {
                work();
            } catch (...) {
            }
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->done = true;
            }
            state->done_cv.notify_all();
        }).detach();
    } catch (...) {
        return RunResult::kNotStarted;
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    return state->done_cv.wait_for(lock, limit, [&state] { return state->done; }) ? RunResult::kDone : RunResult::kTimedOut;
}

// A time for lookups that can be slow: spent once `limit` has passed since it was made.
class TimeBudget {
public:
    explicit TimeBudget(std::chrono::milliseconds limit) : deadline_(std::chrono::steady_clock::now() + limit) {}
    bool Spent() const { return std::chrono::steady_clock::now() >= deadline_; }

private:
    std::chrono::steady_clock::time_point deadline_;
};

// Calls print(i, names_allowed) for each frame i in [0, count): names_allowed is false from the first frame after the budget is spent, for good.
template <typename Print>
void ForEachFrame(size_t count, const TimeBudget& budget, Print print) {
    for (size_t i = 0; i < count; ++i) print(i, !budget.Spent());
}

}  // namespace larecomp::crash

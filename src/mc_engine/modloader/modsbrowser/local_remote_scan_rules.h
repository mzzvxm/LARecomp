#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace mc::modloader {

// The UI owns the request state. Each worker owns its task and result slot, including after close.
template <typename Result>
class LatestModScan {
public:
    using Task = std::function<Result()>;
    struct Completion { std::optional<Result> result; };

    LatestModScan() = default;
    LatestModScan(const LatestModScan&) = delete;
    LatestModScan& operator=(const LatestModScan&) = delete;

    void Request(Task task) {
        Discard();
        pending_ = std::move(task);
    }

    void Discard() {
        pending_ = {};
        accept_active_ = false;
        // Keep the active slot until the worker finishes, even after close and reopen.
    }

    bool Scanning() const { return pending_ || accept_active_; }

    std::optional<Completion> Poll() {
        return Poll([](auto work) { std::thread(std::move(work)).detach(); });
    }

    template <typename Start>
    std::optional<Completion> Poll(Start&& start) {
        if (active_) {
            if (!active_->ready.load(std::memory_order_acquire)) return std::nullopt;
            auto finished = std::move(active_);
            if (std::exchange(accept_active_, false)) return std::move(finished->completion);
        }
        if (!pending_) return std::nullopt;

        auto task = std::exchange(pending_, {});
        try {
            auto run = std::make_shared<Run>();
            start([run, task = std::move(task)] {
                try {
                    run->completion.result.emplace(task());
                } catch (...) {
                    // An empty result reports a failed scan.
                }
                run->ready.store(true, std::memory_order_release);
            });
            active_ = std::move(run);
            accept_active_ = true;
        } catch (...) {
            return Completion{};
        }
        return std::nullopt;
    }

private:
    struct Run {
        Completion completion;
        std::atomic<bool> ready{false};
    };

    Task pending_;
    std::shared_ptr<Run> active_;
    bool accept_active_ = false;
};

template <typename Local, typename Remote>
void RequestModBrowserScans(LatestModScan<Local>& local, typename LatestModScan<Local>::Task task,
                            LatestModScan<Remote>& remote,
                            std::optional<std::chrono::steady_clock::time_point>& remote_wait) {
    local.Request(std::move(task));
    remote.Discard();
    remote_wait = std::chrono::steady_clock::now();
}

struct StartModScanChild {
    std::jthread operator()(auto work) const { return std::jthread(std::move(work)); }
};

template <typename Work, typename Start = StartModScanChild>
void RunModScanChildren(std::size_t count, const Work& work, Start start = {}) {
    std::vector<std::exception_ptr> failures(count);
    {
        // Join children before reading results, including when starting a later child throws.
        std::vector<std::jthread> children;
        children.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            children.emplace_back(start([&, i] {
                try {
                    work();
                } catch (...) {
                    failures[i] = std::current_exception();
                }
            }));
        }
    }
    for (const auto& failure : failures) {
        if (failure) std::rethrow_exception(failure);
    }
}

}  // namespace mc::modloader

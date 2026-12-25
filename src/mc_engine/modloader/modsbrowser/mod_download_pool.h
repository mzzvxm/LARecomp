// Fetching a mod's files several at a time.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace larecomp::browser::download {

// The relay serves this many files at once to one address (kDownloadsPerIp in
// relay_server.cpp) and turns a further request away.
inline constexpr size_t kModDownloadStreams = 3;

// One try at one file.
struct FetchTry {
    enum class Result {
        kDone,
        kBusy,    // the server had no room for it just now: ask again
        kFailed,  // the download ends with `error`
    };
    Result result = Result::kDone;
    std::string error;
};

// How long a busy file is asked for before it is given up, and the pause
// between two asks, which doubles up to `longest_pause`.
struct BusyWait {
    std::chrono::milliseconds limit{30000};
    std::chrono::milliseconds first_pause{20};
    std::chrono::milliseconds longest_pause{1000};
};

// Calls fetch(i, stop) once for every i below `count` that succeeds, on up to
// `streams` threads, and again after a pause while it answers kBusy. The first
// failure sets `stop`, which a running fetch watches, and no further file is
// started. Returns once every thread is done: empty when all files arrived,
// "cancelled" when `cancel` was set, else the first failure.
inline std::string FetchFiles(
    size_t count, size_t streams, const std::atomic<bool>& cancel,
    const std::function<FetchTry(size_t, const std::atomic<bool>& stop)>& fetch, const BusyWait& wait = {}) {
    std::atomic<size_t> next{0};
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::string failure;

    const auto fail = [&](std::string why) {
        std::lock_guard<std::mutex> lock(mutex);
        if (!stop.exchange(true)) failure = std::move(why);
    };
    const auto work = [&] {
        try {
            for (size_t i = next++; i < count; i = next++) {
                auto pause = wait.first_pause;
                std::chrono::steady_clock::time_point busy_since{};
                for (;;) {
                    if (cancel.load() || stop.load()) return;
                    FetchTry tried = fetch(i, stop);
                    if (tried.result == FetchTry::Result::kDone) break;
                    const auto now = std::chrono::steady_clock::now();
                    if (busy_since == std::chrono::steady_clock::time_point{}) busy_since = now;
                    if (tried.result == FetchTry::Result::kFailed || now - busy_since >= wait.limit) {
                        fail(std::move(tried.error));
                        return;
                    }
                    // In short steps, so that a cancel does not wait out the pause.
                    for (auto slept = std::chrono::milliseconds(0); slept < pause && !cancel.load() && !stop.load();
                         slept += std::chrono::milliseconds(10))
                        std::this_thread::sleep_for(std::min(pause - slept, std::chrono::milliseconds(10)));
                    pause = std::min(pause * 2, wait.longest_pause);
                }
            }
        } catch (const std::exception& e) {
            fail(e.what());
        }
    };

    std::vector<std::thread> others;
    const size_t threads = std::min(streams, count);
    others.reserve(threads);
    try {
        while (others.size() + 1 < threads) others.emplace_back(work);
    } catch (const std::system_error&) {
        // The threads that did start do the work.
    }
    work();
    for (std::thread& thread : others) thread.join();

    if (cancel.load()) return "cancelled";
    return failure;
}

}  // namespace larecomp::browser::download

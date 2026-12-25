// Fetching a mod's files several at a time.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace larecomp::browser::download {

// The relay serves at most three files at once to one address (kDownloadsPerIp
// in relay_server.cpp) and turns a further request away. Two players behind one
// address cannot see each other, so a game takes two and leaves one free.
inline constexpr size_t kModDownloadStreams = 2;

// One try at one file.
struct FetchTry {
    enum class Result {
        kDone,
        kBusy,     // the server said it has no room for another download
        kDropped,  // the connection closed without an answer
        kFailed,   // the download ends with `error`
    };
    Result result = Result::kDone;
    std::string error;
};

// What one download learns about its server and keeps from mod to mod.
struct DownloadLine {
    // The server turned a request away: from then on one file at a time.
    std::atomic<bool> narrowed{false};
    // Counted up by the fetches; only whether it moves matters.
    std::atomic<uint64_t> received{0};
};

struct FetchWait {
    // How long a busy server is asked while not a single byte arrives. Behind a
    // shared address the wait is for another player's download to end: the
    // offered set of 110 MB takes 15 minutes at 1 Mbit/s.
    std::chrono::milliseconds busy_limit{std::chrono::minutes(20)};
    // Tries for a connection closed without an answer, which is not a server
    // saying it is busy.
    int dropped_tries = 5;
    // The pause between two asks doubles from the first to the longest.
    std::chrono::milliseconds first_pause{20};
    std::chrono::milliseconds longest_pause{500};
};

// Calls fetch(i, stop) once for every i below `count` that succeeds, on up to
// `streams` threads. A thread whose file is turned away hands it back and ends
// while another still runs; the last one asks again after a pause, and calls
// `waiting` when the server is busy. The first failure sets `stop`, which a
// running fetch watches, and no further file is started. Returns once every
// thread is done: empty when all files arrived, "cancelled" when `cancel` was
// set, else the first failure.
inline std::string FetchFiles(
    size_t count, size_t streams, const std::atomic<bool>& cancel, DownloadLine& line,
    const std::function<FetchTry(size_t, const std::atomic<bool>& stop)>& fetch,
    const std::function<void()>& waiting = {}, const FetchWait& wait = {}) {
    std::atomic<bool> stop{false};
    std::mutex mutex;  // the queue, the threads still running and the failure
    std::deque<size_t> queue;
    for (size_t i = 0; i < count; ++i) queue.push_back(i);
    size_t running = 0;
    std::string failure;

    const auto fail = [&](std::string why) {
        std::lock_guard<std::mutex> lock(mutex);
        if (!stop.exchange(true)) failure = std::move(why);
    };
    const auto work = [&] {
        try {
            for (;;) {
                size_t i = 0;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (queue.empty() || cancel.load() || stop.load() || (line.narrowed && running > 1)) {
                        --running;
                        return;
                    }
                    i = queue.front();
                    queue.pop_front();
                }
                auto pause = wait.first_pause;
                std::chrono::steady_clock::time_point quiet_since{};
                uint64_t seen = 0;
                int dropped = 0;
                for (;;) {
                    if (cancel.load() || stop.load()) break;
                    FetchTry tried = fetch(i, stop);
                    if (tried.result == FetchTry::Result::kDone) break;
                    if (tried.result == FetchTry::Result::kFailed) {
                        fail(std::move(tried.error));
                        break;
                    }
                    line.narrowed = true;
                    {
                        // Give way: the file goes to a thread that stays.
                        std::lock_guard<std::mutex> lock(mutex);
                        if (running > 1) {
                            queue.push_front(i);
                            --running;
                            return;
                        }
                    }
                    const auto now = std::chrono::steady_clock::now();
                    if (tried.result == FetchTry::Result::kDropped) {
                        if (++dropped >= wait.dropped_tries) {
                            fail(std::move(tried.error));
                            break;
                        }
                    } else {
                        dropped = 0;
                        const uint64_t received = line.received.load();
                        if (quiet_since == std::chrono::steady_clock::time_point{} || received != seen) {
                            quiet_since = now;
                            seen = received;
                        }
                        if (now - quiet_since >= wait.busy_limit) {
                            fail(std::move(tried.error));
                            break;
                        }
                        if (waiting) waiting();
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
            std::lock_guard<std::mutex> lock(mutex);
            --running;
        }
    };

    std::vector<std::thread> others;
    const size_t threads = std::max<size_t>(1, std::min(streams, count));
    others.reserve(threads);
    running = threads;
    try {
        while (others.size() + 1 < threads) others.emplace_back(work);
    } catch (const std::system_error&) {
        // The threads that did start do the work.
        std::lock_guard<std::mutex> lock(mutex);
        running -= threads - 1 - others.size();
    }
    work();
    for (std::thread& thread : others) thread.join();

    if (cancel.load()) return "cancelled";
    return failure;
}

}  // namespace larecomp::browser::download

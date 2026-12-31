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
        kLost,     // no connection, or it was cut or went silent on the way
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
    // When a connection last failed, in steady clock milliseconds: failures close
    // together are one burst.
    std::atomic<int64_t> troubled_at{0};
};

struct FetchWait {
    // How long a busy server is asked while not a single byte arrives. Behind a
    // shared address the wait is for another player's download to end: the
    // offered set of 110 MB takes 15 minutes at 1 Mbit/s.
    std::chrono::milliseconds busy_limit{std::chrono::minutes(20)};
    // How long a file whose connection fails is tried again while neither it nor
    // another file gets any further.
    std::chrono::milliseconds lost_limit{std::chrono::seconds(60)};
    // The pause between two tries doubles from the first to the longest.
    std::chrono::milliseconds first_pause{20};
    std::chrono::milliseconds longest_pause{500};
    std::chrono::milliseconds longest_lost_pause{std::chrono::seconds(5)};
    // The longest a connect or a receive may bring nothing.
    std::chrono::milliseconds idle_timeout{std::chrono::seconds(15)};
    // Connection failures this long after the last one are a new burst.
    std::chrono::milliseconds burst_gap{std::chrono::seconds(10)};
    // The list of mods and their mod.toml: the longest they are asked again for,
    // and the longest one try waits for its first byte.
    std::chrono::milliseconds list_limit{std::chrono::seconds(10)};
    std::chrono::milliseconds list_try{std::chrono::seconds(3)};
};

// Calls fetch(i, stop) once for every i below `count` that succeeds, on up to
// `streams` threads. A thread whose file is turned away hands it back and ends
// while another still runs; the last one asks again after a pause, and calls
// `waiting` when the server is busy. A thread whose connection was lost keeps its
// file and tries it again; `trouble` hears of each failed try, and whether it is
// the first of a burst.
// `line.received` must count only bytes that take a file further than any
// earlier try did. The first failure sets `stop`, which a
// running fetch watches, and no further file is started. Returns once every
// thread is done: empty when all files arrived, "cancelled" when `cancel` was
// set, else the first failure.
inline std::string FetchFiles(
    size_t count, size_t streams, const std::atomic<bool>& cancel, DownloadLine& line,
    const std::function<FetchTry(size_t, const std::atomic<bool>& stop)>& fetch,
    const std::function<void()>& waiting = {}, const FetchWait& wait = {},
    const std::function<void(const std::string&, bool new_burst)>& trouble = {}) {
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
                for (;;) {
                    if (cancel.load() || stop.load()) break;
                    FetchTry tried = fetch(i, stop);
                    if (tried.result == FetchTry::Result::kDone) break;
                    if (tried.result == FetchTry::Result::kFailed) {
                        fail(std::move(tried.error));
                        break;
                    }
                    const bool busy = tried.result == FetchTry::Result::kBusy;
                    if (tried.result != FetchTry::Result::kLost) {
                        line.narrowed = true;
                        // Give way: the file goes to a thread that stays.
                        std::lock_guard<std::mutex> lock(mutex);
                        if (running > 1) {
                            queue.push_front(i);
                            --running;
                            return;
                        }
                    }
                    const auto now = std::chrono::steady_clock::now();
                    const uint64_t received = line.received.load();
                    if (quiet_since == std::chrono::steady_clock::time_point{} || received != seen) {
                        quiet_since = now;
                        seen = received;
                        pause = wait.first_pause;
                    }
                    if (now - quiet_since >= (busy ? wait.busy_limit : wait.lost_limit)) {
                        fail(std::move(tried.error));
                        break;
                    }
                    if (busy) {
                        if (waiting) waiting();
                    } else {
                        const int64_t at = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
                        const int64_t last = line.troubled_at.exchange(at);
                        if (trouble) trouble(tried.error, last == 0 || at - last > wait.burst_gap.count());
                    }
                    // In short steps, so that a cancel does not wait out the pause.
                    for (auto slept = std::chrono::milliseconds(0); slept < pause && !cancel.load() && !stop.load();
                         slept += std::chrono::milliseconds(10))
                        std::this_thread::sleep_for((std::min)(pause - slept, std::chrono::milliseconds(10)));
                    pause = (std::min)(pause * 2, busy ? wait.longest_pause : wait.longest_lost_pause);
                }
            }
        } catch (const std::exception& e) {
            fail(e.what());
            std::lock_guard<std::mutex> lock(mutex);
            --running;
        }
    };

    std::vector<std::thread> others;
    const size_t threads = (std::max<size_t>)(1, (std::min)(streams, count));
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

// Work on several threads whose results are used in order, on the caller's.
#pragma once

#include <algorithm>
#include <cfenv>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

namespace mc::modloader {

// The calling thread's floating point modes (rounding, denormals), to give to
// the threads that compute for it: the same input must make the same bytes on
// any of them.
class FloatModes {
 public:
    FloatModes() {
        std::fegetenv(&env_);
#if defined(_M_X64) || defined(__x86_64__)
        csr_ = _mm_getcsr();
#endif
    }
    void Apply() const {
        std::fesetenv(&env_);
#if defined(_M_X64) || defined(__x86_64__)
        _mm_setcsr(csr_);
#endif
    }

 private:
    std::fenv_t env_{};
    unsigned csr_ = 0;
};

// Threads for building mods: all but one of the machine's, and no more than
// `most`, which bounds the memory the builds hold at once.
inline unsigned BuildThreads(unsigned hardware, unsigned most = 8) {
    return std::clamp(hardware > 1 ? hardware - 1 : 1u, 1u, std::max(most, 1u));
}

// Calls produce(i) for every i below `count` on up to `threads` threads and
// use(i, result) on this one, in order of i. The threads run with this one's
// floating point modes. No thread starts an item `threads`
// * 2 or more ahead of the one being used, which bounds the results that wait.
// With one thread, or when none can be started, each item is produced and used
// in turn on this thread. An exception from produce(i) comes out here in place
// of use(i).
template <class Produce, class Use>
void OrderedParallel(size_t count, unsigned threads, const Produce& produce, const Use& use) {
    using Result = decltype(produce(size_t{0}));
    struct Slot {
        std::optional<Result> result;
        std::exception_ptr error;
        bool ready = false;
    };
    struct Shared {
        std::mutex mutex;
        std::condition_variable changed;
        size_t next = 0;
        size_t used = 0;
        bool stop = false;
    } shared;

    std::vector<Slot> slots(threads > 1 && count > 1 ? count : 0);
    const size_t ahead = size_t{threads} * 2;
    const FloatModes modes;
    const auto work = [&] {
        modes.Apply();
        for (;;) {
            size_t i = 0;
            {
                std::unique_lock lock(shared.mutex);
                shared.changed.wait(lock, [&] {
                    return shared.stop || shared.next >= count || shared.next < shared.used + ahead;
                });
                if (shared.stop || shared.next >= count) return;
                i = shared.next++;
            }
            Slot done;
            try {
                done.result.emplace(produce(i));
            } catch (...) {
                done.error = std::current_exception();
            }
            done.ready = true;
            {
                std::lock_guard lock(shared.mutex);
                slots[i] = std::move(done);
            }
            shared.changed.notify_all();
        }
    };

    // Stops and joins however this function is left.
    struct Pool {
        Shared& shared;
        std::vector<std::thread> threads;
        ~Pool() {
            {
                std::lock_guard lock(shared.mutex);
                shared.stop = true;
            }
            shared.changed.notify_all();
            for (std::thread& thread : threads) thread.join();
        }
    } pool{shared, {}};

    if (!slots.empty()) {
        pool.threads.reserve(threads);
        try {
            for (size_t n = std::min<size_t>(threads, count); pool.threads.size() < n;)
                pool.threads.emplace_back(work);
        } catch (const std::system_error&) {
            // The threads that did start do the work.
        }
    }
    if (pool.threads.empty()) {
        for (size_t i = 0; i < count; ++i) use(i, produce(i));
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        Slot slot;
        {
            std::unique_lock lock(shared.mutex);
            shared.changed.wait(lock, [&] { return slots[i].ready; });
            slot = std::move(slots[i]);
        }
        if (slot.error) std::rethrow_exception(slot.error);
        use(i, std::move(*slot.result));
        {
            std::lock_guard lock(shared.mutex);
            shared.used = i + 1;
        }
        shared.changed.notify_all();
    }
}

}  // namespace mc::modloader

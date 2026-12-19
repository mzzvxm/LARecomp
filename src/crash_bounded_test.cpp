// A check that needs no game: the limits on the time a crash report may take (crash_bounded.h). The report's wait is a lock another thread holds:
// the test holds a mutex itself and gives the work that wants it.
// Build: cmake --build <build dir> --target larecomp_crash_bounded_test, then run it; exit 0 = passed.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

#include "crash_bounded.h"

using larecomp::crash::ForEachFrame;
using larecomp::crash::RunResult;
using larecomp::crash::RunWithin;
using larecomp::crash::TimeBudget;
using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

// Every allocation of the program can be made to fail: g_fail_in is the number of allocations to let through first (-1: none fails).
std::atomic<int> g_fail_in{-1};

long Elapsed(Clock::time_point since) { return static_cast<long>(std::chrono::duration_cast<milliseconds>(Clock::now() - since).count()); }

}  // namespace

void* operator new(std::size_t size) {
    int left = g_fail_in.load();
    while (left >= 0 && !g_fail_in.compare_exchange_weak(left, left == 0 ? -1 : left - 1)) {
    }
    if (left == 0) throw std::bad_alloc();
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main() {
    // Work that finishes: true, at once.
    {
        std::atomic<bool> ran{false};
        const auto start = Clock::now();
        CHECK(RunWithin(milliseconds(2000), [&ran] { ran = true; }) == RunResult::kDone && ran.load());
        CHECK(Elapsed(start) < 1500);
    }

    // Work that waits on a lock another thread holds: false once the limit has passed, not before and not much after.
    {
        std::mutex held;
        std::atomic<bool> got_it{false};
        held.lock();
        const auto start = Clock::now();
        CHECK(RunWithin(milliseconds(150), [&held, &got_it] {
            std::lock_guard<std::mutex> lock(held);
            got_it = true;
        }) == RunResult::kTimedOut);
        const long waited = Elapsed(start);
        CHECK(waited >= 140 && waited < 1500);
        CHECK(!got_it.load());
        // The helper is left behind, not stopped: when the lock is let go it finishes (it must not touch anything gone).
        held.unlock();
        for (int i = 0; i < 200 && !got_it.load(); ++i) std::this_thread::sleep_for(milliseconds(10));
        CHECK(got_it.load());
    }

    // Work that throws is over: true, and the process goes on.
    CHECK(RunWithin(milliseconds(2000), [] { throw 1; }) == RunResult::kDone);

    // An allocation that fails, the first (the shared state) or the next (the thread): nothing escapes, the work does not run, and it is not run
    // here either. Further on every allocation succeeds and the work runs.
    for (int pass = 0; pass < 6; ++pass) {
        std::atomic<bool> ran{false};
        RunResult result = RunResult::kDone;
        bool escaped = false;
        g_fail_in = pass;
        try {
            result = RunWithin(milliseconds(1000), [&ran] { ran = true; });
        } catch (...) {
            escaped = true;
        }
        g_fail_in = -1;
        CHECK(!escaped);
        if (pass < 2) CHECK(result == RunResult::kNotStarted);
        if (result == RunResult::kNotStarted) CHECK(!ran.load());
        if (result == RunResult::kDone) CHECK(ran.load());
        if (pass == 5) CHECK(result == RunResult::kDone);
    }

    // A time budget: not spent at the start, spent after its time; the frames after that are not allowed names, for good.
    {
        const TimeBudget budget(milliseconds(80));
        CHECK(!budget.Spent());
        std::this_thread::sleep_for(milliseconds(120));
        CHECK(budget.Spent());
    }
    {
        const TimeBudget budget(milliseconds(70));
        std::vector<bool> allowed;
        ForEachFrame(6, budget, [&allowed](size_t, bool names) {
            allowed.push_back(names);
            std::this_thread::sleep_for(milliseconds(40));  // a lookup that is slow
        });
        CHECK(allowed.size() == 6);  // every frame is still written
        CHECK(allowed.front() && !allowed.back());
        bool spent = false, back_on = false;
        for (const bool names : allowed) {
            spent = spent || !names;
            back_on = back_on || (spent && names);
        }
        CHECK(!back_on);
    }
    {
        const TimeBudget plenty(milliseconds(60000));
        int named = 0;
        ForEachFrame(4, plenty, [&named](size_t, bool names) { named += names ? 1 : 0; });
        CHECK(named == 4);
    }

    if (g_failed) {
        std::printf("%d of %d checks failed\n", g_failed, g_checks);
        return 1;
    }
    std::printf("crash_bounded_test: %d checks passed\n", g_checks);
    return 0;
}

// read_retry.h against a model of the game's read loop and frame hand-over. The model follows the game's code as read, so it
// checks the rule, not the game.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <thread>

#include "mc_engine/hooks/read_retry.h"

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    ++g_failed;
    std::printf("FAIL: %s\n", what);
}

// The game's loop (sub_821C4F98): a failed try sets the flag and is repeated.
int GameRead(uint8_t& flag, int failures) {
    int tries = 1;
    while (failures-- > 0) {
        flag = 1;
        ++tries;
    }
    return tries;
}

// The game thread gets its frame back only when the render thread reports it done, which it does while the flag is clear.
bool FrameComesBack(uint8_t flag) { return flag == 0; }

// Hold the first open between choosing a slot and publishing it. Without
// exclusion the second open takes that same slot and loses it on close.
void CheckPackfileSlots(bool guarded) {
    using namespace std::chrono_literals;
    auto run = [guarded](auto change) {
        if (guarded) larecomp::archive::ChangePackfileSlots(change);
        else change();
    };
    std::atomic<int> slots[2]{};
    std::promise<void> chosen, competing, published;
    auto other_ready = competing.get_future();
    auto other_done = published.get_future();
    int second = -1;
    std::thread other([&] {
        chosen.get_future().wait();
        competing.set_value();
        run([&] {
            second = slots[0] ? 1 : 0;
            slots[second] = 2;
        });
        published.set_value();
    });
    run([&] {
        chosen.set_value();
        other_ready.wait();
        other_done.wait_for(guarded ? 100ms : 2s);
        slots[0] = 1;
    });
    other.join();
    run([&] { slots[0] = 0; });
    Check(guarded ? second == 1 && slots[second] == 2 : second == 0 && !slots[second],
          guarded ? "closing the first file leaves the second readable" : "overlapping opens can lose a file");
}

}  // namespace

int main() {
    for (int success : {1, 2, 3, 4}) {
        uint32_t stream = 10;
        int opens = 0, closes = 0, parses = 0;
        const auto doc = larecomp::readretry::RetryDocument(stream,
            [&](uint32_t s) { Check(s == 10u + closes++, "close each failed stream once"); },
            [&](int attempt) {
                Check(attempt == ++opens && closes == opens, "close before reopening");
                return 10u + opens;
            },
            [&](uint32_t s) {
                Check(s == 10u + ++parses, "parse the replacement stream");
                return parses == success ? 42u : 0u;
            });
        Check(doc == (success <= 3 ? 42u : 0u) && parses == std::min(success, 3) &&
              opens == parses && stream == 10u + opens, "stop at success or three retries, keep final stream");
    }
    uint32_t missing = 7;
    int closed = 0, opened = 0;
    Check(!larecomp::readretry::RetryDocument(missing, [&](uint32_t) { ++closed; },
          [&](int) { ++opened; return 0u; }, [](uint32_t) { Check(false, "never parse a failed open"); return 1u; })
          && closed == 1 && opened == 3 && !missing, "a failed reopen leaves no dangling stream");
    CheckPackfileSlots(false);
    CheckPackfileSlots(true);
    using larecomp::readretry::ReadAndRelease;

    uint8_t flag = 0;
    int tries = 0;
    Check(!ReadAndRelease(flag, [&] { tries = GameRead(flag, 0); }), "a read that works is not reported");
    Check(tries == 1 && flag == 0, "a read that works is left alone");

    GameRead(flag, 1);
    Check(!FrameComesBack(flag), "without the release one failed try stops the frames for good");

    flag = 0;
    Check(ReadAndRelease(flag, [&] { tries = GameRead(flag, 3); }), "a read that failed first is reported");
    Check(tries == 4, "the game's own retries all ran");
    Check(flag == 0 && FrameComesBack(flag), "the frames come back after it");

    bool during = false;
    ReadAndRelease(flag, [&] {
        GameRead(flag, 1);
        during = flag == 1;
    });
    Check(during, "the flag is the game's while the read is still being repeated");

    if (g_failed == 0) std::printf("read_retry_test: passed\n");
    return g_failed == 0 ? 0 : 1;
}

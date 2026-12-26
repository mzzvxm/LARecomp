// read_retry.h against a model of the game's read loop and frame hand-over. The model follows the game's code as read, so it
// checks the rule, not the game.

#include <cstdio>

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

}  // namespace

int main() {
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

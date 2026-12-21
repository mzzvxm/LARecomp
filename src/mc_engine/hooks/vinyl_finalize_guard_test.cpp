#include "vinyl_finalize_guard.h"

#include <cstdio>

using mc::vinyl_finalize::Result;
using mc::vinyl_finalize::Step;

static int checks = 0;
static int failures = 0;

static void Check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

static bool Restamps(uint32_t tick, uint32_t target, bool busy = false, bool enabled = true) {
    return Step(tick, target, busy, enabled).restamp;
}

int main() {
    Result r = Step(3, 2563, false, true);
    Check(r.restamp && r.target == 3, "reset: counter below its stamp re-stamps at the current tick");
    Check(!Restamps(4, 3), "reset: after re-stamp a normal advance is untouched");
    for (uint32_t tick = 4; tick <= 9; ++tick) {
        Check(!Restamps(tick, 3), "reset: the game's six-tick wait proceeds from the new stamp");
    }
    for (uint32_t tick = 100; tick <= 107; ++tick) {
        Check(!Restamps(tick, 100), "normal advance: tick at or above the stamp is untouched");
    }
    Check(!Restamps(0, 0), "normal advance: equal tick and stamp is untouched");
    Check(!Restamps(2563, 2563), "resume: a stamp already at the current tick is untouched");
    Check(!Restamps(2564, 2563), "resume: one tick after the stamp is untouched");
    r = Step(99, 100, false, true);
    Check(r.restamp && r.target == 99, "boundary: tick one below the stamp re-stamps");
    Check(!Restamps(5, 0xFFFFFFFAu),
          "wrap: a counter that wrapped past its stamp is not re-stamped");
    Check(Restamps(0xFFFFFFF9u, 0xFFFFFFFAu),
          "wrap: a counter just below a stamp near the top re-stamps");
    r = Step(3, 2563, false, true);
    Result again = Step(1, r.target, false, true);
    Check(again.restamp && again.target == 1,
          "second reset: a re-stamped wait re-stamps again when the counter drops below it");
    Check(!Restamps(2, 1), "second reset: normal advance after the second stamp is untouched");
    Check(!Restamps(3, 2563, true), "busy: an async job blocks the re-stamp");
    Check(!Restamps(3, 2563, false, false), "disabled: the switch blocks the re-stamp");
    Check(!Restamps(0, 0, true), "busy: equal tick is untouched");
    std::printf("vinyl_finalize_guard_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}

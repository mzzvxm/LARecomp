#include "vinyl_prefetch_policy.h"

#include <cstdio>

using mc::vinyl_prefetch::Gate;

static int failures = 0;

static void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

int main() {
    Gate gate;
    Check(gate.Want(false, false, 16) == 16, "a clean frame asks for the full prefetch");
    Check(gate.Want(false, false, 0) == 0, "a zero budget asks for nothing");
    Check(!gate.GaveUp(), "a clean frame does not give up");

    // A streamer allocation failure is a per-frame flag: pause, then resume.
    Check(gate.Want(false, true, 16) == 0, "an allocation failure pauses prefetch");
    Check(!gate.GaveUp(), "an allocation failure is not a permanent give-up");
    Check(gate.Want(false, false, 16) == 16, "prefetch resumes on the next clean frame");

    // A real progress stall still ends prefetch for this regeneration.
    Check(gate.Want(true, false, 16) == 0, "a stall stops prefetch");
    Check(gate.GaveUp(), "a stall is remembered");
    Check(gate.Want(false, false, 16) == 0, "a stalled regen stays at the game pace");
    gate.Reset();
    Check(gate.Want(false, false, 16) == 16, "a new regeneration starts clean");

    if (failures == 0) std::printf("vinyl_prefetch_gate_test: 10 checks, 0 failed\n");
    return failures ? 1 : 0;
}

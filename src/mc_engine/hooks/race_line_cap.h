#pragma once
//
// The pure part of the Race Line rate cap (hooks/race_line.cpp): one planner's schedule. Nothing here knows the game or the SDK
// (the standard library only), so race_line_test.cpp compiles it alone.
//
// The cap lets a planner's job run 30 times a second (race_line_max_hz) of the GAME's time: the schedule adds up the steps of the
// updates that ask for the job. It never looks at the host's clock, because the job is part of the simulation. A replay stores the
// player's controls and the step of every update and simulates the other racers again; a job that runs in another update than it did
// in the race steers its racer differently, and the game ends the replay at the first difference.
//
#include <algorithm>
#include <cstdint>

namespace race_line {

// An update's step in nanoseconds. A step that is not a positive number moves nothing; one over a second (longer than any interval)
// counts as a second.
inline int64_t StepNs(float seconds) {
    if (!(seconds > 0.0f)) return 0;
    return static_cast<int64_t>(static_cast<double>(std::min(seconds, 1.0f)) * 1e9);
}

// One planner's schedule (the caller holds the lock that guards it). A new one is what the planner has after the game resets it:
// its state then depends only on the updates since, not on an earlier race or on another pass of the same replay.
struct RateSchedule {
    bool started = false;
    int64_t wait_ns = 0;  // game time left until the next job is due

    // An update asks for the job: true when it runs now. `same_layout`: the planner's layout is the one the last job saw (a changed
    // layout always runs the job, and so does the first call).
    bool Due(bool same_layout, int64_t step_ns, int64_t interval_ns) {
        if (!started) {
            started = true;
            wait_ns = interval_ns;
            return true;
        }
        wait_ns -= step_ns;
        if (same_layout && wait_ns > 0) return false;
        // keep the long-run rate: the next slot follows the last one, unless the planner fell far behind or the layout forced this run
        wait_ns = (!same_layout || wait_ns < -interval_ns) ? interval_ns : wait_ns + interval_ns;
        return true;
    }
};

}  // namespace race_line

// Check of the police dots' flash rate (map_blink.h). It needs no game and exits 0 when every
// check holds.
//
//   clang++ -std=c++20 -O1 -Wall -Wextra -I src/mc_engine/hooks src/mc_engine/hooks/map_blink_test.cpp -o map_blink_test

#include <cstdint>
#include <cstdio>
#include <limits>

#include "map_blink.h"

namespace {

int g_failed = 0;

void Check(bool ok, const char* what, double value) {
    if (ok) return;
    ++g_failed;
    std::printf("FAILED: %s (%g)\n", what, value);
}

struct Run {
    uint32_t steps = 0;
    uint32_t most = 0;  // the most steps one update took
    double seconds = 0.0;
};

// `updates` updates whose lengths are taken from `frames` in turn, in single precision as the game
// holds them.
template <int N>
Run Play(const float (&frames)[N], int updates) {
    mc::ui::MapBlinkClock clock;
    Run run;
    for (int i = 0; i < updates; ++i) {
        const float dt = frames[i % N];
        const uint32_t steps = clock.Steps(dt);
        run.steps += steps;
        if (steps > run.most) run.most = steps;
        run.seconds += dt;
    }
    return run;
}

// Ten minutes at a steady rate: 30 steps a second, to within one step.
void Steady(float fps, uint32_t most) {
    const float frames[] = {1.0f / fps};
    const Run run = Play(frames, static_cast<int>(600.0f * fps));
    const double expected = run.seconds * 30.0;
    Check(run.steps + 1.0 >= expected && run.steps <= expected + 1.0, "steps in ten minutes", run.steps - expected);
    Check(run.most == most, "most steps in one update", fps);
}

}  // namespace

int main() {
    // At the console's rate every update is one step: the game's own behaviour.
    {
        mc::ui::MapBlinkClock clock;
        int other = 0;
        for (int i = 0; i < 30 * 600; ++i) other += clock.Steps(1.0f / 30.0f) != 1;
        Check(other == 0, "30 FPS: updates that did not take exactly one step", other);
    }
    // At 60 FPS every second update.
    {
        mc::ui::MapBlinkClock clock;
        int wrong = 0;
        for (int i = 0; i < 60 * 600; ++i) wrong += clock.Steps(1.0f / 60.0f) != static_cast<uint32_t>(i & 1);
        Check(wrong == 0, "60 FPS: updates out of the one-in-two pattern", wrong);
    }
    Steady(30.0f, 1);
    Steady(60.0f, 1);
    Steady(144.0f, 1);
    Steady(1000.0f, 1);
    Steady(20.0f, 2);

    const float uneven[] = {0.0041f, 0.0167f, 0.0069f, 0.0333f, 0.0125f, 0.050f, 0.0021f};
    const Run run = Play(uneven, 70000);
    const double expected = run.seconds * 30.0;
    Check(run.steps + 1.0 >= expected && run.steps <= expected + 1.0, "uneven frame rate", run.steps - expected);

    // An update with no time (or a bad one) holds the color; a very long one is one step.
    mc::ui::MapBlinkClock clock;
    Check(clock.Steps(0.0) == 0, "no time", 0);
    Check(clock.Steps(-1.0) == 0, "negative time", 0);
    Check(clock.Steps(std::numeric_limits<double>::quiet_NaN()) == 0, "not a number", 0);
    Check(clock.Steps(3.0) == 1, "a stall", 3.0);
    Check(clock.Steps(1.0f / 30.0f) == 1, "the update after a stall", 0);

    std::printf("map blink: %s\n", g_failed ? "FAILED" : "all checks passed");
    return g_failed ? 1 : 0;
}

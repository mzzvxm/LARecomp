// Unit test of timer_carry.h: the whole-millisecond clock with a carried fraction.
//   clang++ -std=c++23 -O2 -I src/mc_engine/hooks src/mc_engine/hooks/timer_carry_test.cpp
// Exit code 0 = all passed.

#include "timer_carry.h"

#include <cstdio>
#include <limits>
#include <vector>

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) ++g_failed;
}

struct Clock {
    mc::WholeMsCarry carry;
    int32_t value = 0;
    void Step(double ms) { value += static_cast<int32_t>(carry.Take(value, ms)); }
};

// The clock's value after every frame of a race that starts at `start`.
std::vector<int32_t> Race(Clock& clock, int32_t start, double ms, int frames) {
    std::vector<int32_t> out;
    clock.value = start;
    for (int i = 0; i < frames; ++i) {
        clock.Step(ms);
        out.push_back(clock.value);
    }
    return out;
}

}  // namespace

int main() {
    for (const double fps : {30.0, 60.0, 144.0, 360.0}) {
        Clock clock;
        for (int i = 0; i < static_cast<int>(fps) * 60; ++i) clock.Step(1000.0 / fps);
        Check(clock.value >= 59999 && clock.value <= 60000, "a minute of frames is a minute on the clock");
    }

    // A race after 7 frames of something else, and its replay after 1000 more: the same clock in every frame.
    bool same = true;
    for (const double fps : {30.0, 60.0, 144.0, 360.0}) {
        for (int before = 0; before < 40; ++before) {
            Clock clock;
            clock.value = 5000;
            for (int i = 0; i < before; ++i) clock.Step(1000.0 / 59.3);
            const auto race = Race(clock, -4000, 1000.0 / fps, 1500);
            for (int i = 0; i < 1000 + before; ++i) clock.Step(1000.0 / 61.7);
            same = same && Race(clock, -4000, 1000.0 / fps, 1500) == race;
        }
    }
    Check(same, "a replay's clock is the race's, whatever ran before each");

    Clock negative;
    negative.value = -100;
    for (int i = 0; i < 12; ++i) negative.Step(1000.0 / 60.0);
    Check(negative.value == 99 || negative.value == 100, "a clock that counts up through zero keeps its fraction");

    mc::WholeMsCarry bad;
    (void)bad.Take(0, 0.75);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    Check(std::isnan(bad.Take(0, nan)) && bad.Take(0, 0.75) == 0.0, "a frame time that is not a number leaves no fraction");

    Check(mc::WholeMsCarry{}.Take(std::numeric_limits<int32_t>::max(), 1.0) == 1.0, "the clock may wrap");

    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}

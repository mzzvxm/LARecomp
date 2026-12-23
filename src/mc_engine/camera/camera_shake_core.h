// The camera shake's rate (hooks/camera.cpp, sub_82314E58), in plain C++ so that camera_shake_test.cpp can check it without the game.
//
// The game's shake generator adds a fresh random jolt to its waves on every update. On the console that is 30 new positions a second; at a
// higher frame rate the camera was jolted that many times a second instead, each jolt as large, which reads as a much stronger and harsher
// shake. So above 30 updates a second a generator's output is taken 30 times a second of game time and held in between: what is on screen at
// any moment is what the console would show.
#pragma once

#include <cmath>

namespace larecomp::camshake {

constexpr double kConsoleShakeHz = 30.0;

struct ShakeClock {
    double steps = 0.0;  // console steps since the value in use was taken
    bool taken = false;  // a value is held
};

// Once per update and generator, with the update's time step. True when this update's value is the one to show and to hold.
// Every update takes its own value at 30 updates a second or fewer, when no time passes, and on the first call.
inline bool ShakeTakesNewValue(ShakeClock& c, double dt) {
    if (!(dt > 0.0)) return true;
    c.steps += dt * kConsoleShakeHz;
    constexpr double kRound = 0.001;  // 30 updates of 1/60 s are not exactly 15 console steps in floating point
    if (c.taken && c.steps < 1.0 - kRound) return false;
    c.steps = c.taken ? c.steps - std::floor(c.steps + kRound) : 0.0;
    c.taken = true;
    return true;
}

}  // namespace larecomp::camshake

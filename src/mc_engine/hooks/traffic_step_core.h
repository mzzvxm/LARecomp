// Where a traffic car is drawn when frames are uneven (traffic_step.cpp), in plain C++ so that traffic_step_test.cpp can check it
// without the game.
//
// The game moves a traffic car by speed x the PREVIOUS update's length, and the position the car is drawn from is one update older
// still. The frame is shown for this update's length, and everything else (the player's car, the camera) has moved by this one. At a
// steady frame rate that is only a fixed delay. When frames come early or late, the traffic steps long on the short frames and short
// on the long ones.
//
// The car is drawn at position + velocity x ((this step - average) + (the step before - average)). Its movement from frame to frame
// then follows this update's step, and at a steady frame rate it is drawn exactly where the game has it.
#pragma once

#include <algorithm>
#include <cmath>

namespace larecomp::traffic_step {

constexpr double kAverageSeconds = 0.5;         // time constant of the average update length
constexpr double kMostSpeed = 150.0;            // metres a second; faster is a car put somewhere else
constexpr double kLongestStep = 0.1;            // a hitch counts as this much at most
constexpr double kLongestStart = 1.0 / 30.0;    // and the first updates as this much
constexpr double kShortestStart = 1.0 / 360.0;  // one very short frame does not set the average below this

// The lengths of the last two updates, the time scale each ran at, and the average length before the time scale. Averaging before the
// scale means slow motion, and the way into and out of it, does not count as uneven frames.
struct Steps {
    double last = 0.0;     // this update's length in seconds, after the time scale
    double before = 0.0;   // the update before: what the positions drawn now moved by
    double last_scale = 1.0;
    double before_scale = 1.0;
    double average = 0.0;  // before the time scale; 0 before the first update
    bool second = false;

    // Once per update, with its length after and before the time scale. A length of zero (the game is held) starts the average again.
    void Take(double dt, double unscaled) {
        before = last;
        before_scale = last_scale;
        last = dt > 0.0 ? std::min(dt, kLongestStep) : 0.0;
        last_scale = dt > 0.0 && unscaled > 0.0 ? dt / unscaled : 1.0;
        if (!(last > 0.0)) {
            average = 0.0;
            return;
        }
        const double real = std::min(dt / last_scale, kLongestStep);
        const double start = std::clamp(real, kShortestStart, kLongestStart);
        if (!(average > 0.0)) {
            average = start;
            second = true;
        } else if (second) {
            average = std::min(average, start);
            second = false;
        } else {
            average += (real - average) * (1.0 - std::exp(-average / kAverageSeconds));
        }
    }
};

// What to add to the drawn position: `now` is the car's simulation position after this update and `previous` after the one before.
// False, with nothing to add, when there is no movement to judge by or the car was put somewhere else.
inline bool DrawOffset(const float (&now)[3], const float (&previous)[3], const Steps& steps, float (&add)[3]) {
    add[0] = add[1] = add[2] = 0.0f;
    if (!(steps.last > 0.0) || !(steps.before > 0.0) || !(steps.average > 0.0)) return false;
    double square = 0.0;
    float moved[3];
    for (int i = 0; i < 3; ++i) {
        moved[i] = now[i] - previous[i];
        square += double(moved[i]) * moved[i];
    }
    const double limit = kMostSpeed * steps.before;
    if (!(square <= limit * limit)) return false;
    const double share = (steps.last - steps.average * steps.last_scale + steps.before - steps.average * steps.before_scale) / steps.before;
    for (int i = 0; i < 3; ++i) add[i] = static_cast<float>(moved[i] * share);
    return true;
}

// Whether `root`, the position a car is about to be drawn from, is the one the game wrote during this update: the car's position of
// the update before, a little lower (the game puts the model 25 mm under it). Anything else was not refreshed, belongs to something
// else or has been corrected already, and is left alone.
inline bool FreshRoot(const float (&root)[3], const float (&previous)[3]) {
    return std::abs(root[0] - previous[0]) < 0.002f && std::abs(root[2] - previous[2]) < 0.002f && std::abs(root[1] - previous[1]) < 0.1f;
}

}  // namespace larecomp::traffic_step

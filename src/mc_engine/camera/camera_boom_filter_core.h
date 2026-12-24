// The camera boom's position filter with uneven frames (hooks/camera.cpp, in sub_82320298), in plain C++ so that
// camera_boom_filter_test.cpp can check it without the game.
//
// Each update the game moves the camera from where it was towards where the boom wants it, in the car's own axes, by a share k per axis.
// "Where it was" is a place in the world, so the car's movement of this update counts against it: at a steady speed the camera sits
// speed x dt x (1 - k) / k behind its target. The distance follows the update's length dt, so frames that come a few milliseconds early or
// late move the eye against the cabin, more the faster the car.
//
// Only the uneven part is taken out: the camera trails by speed x average dt x (1 - k) / k. The game's share and formula stay, and at a
// steady frame rate the target is untouched, so anything added to the camera after the filter (the mouse's turn, a placement) comes back
// through it exactly as before. A frame rate that changes and stays moves the camera to its new place over about a second.
#pragma once

#include <algorithm>
#include <cmath>

namespace larecomp::camboom {

constexpr double kAverageSeconds = 0.5;       // time constant of the average update length
constexpr double kMostSpeed = 150.0;          // metres a second; faster is a car put somewhere else
constexpr double kLongestSample = 0.1;        // a hitch counts as this much at most
constexpr double kLongestStart = 1.0 / 30.0;  // and the first updates as this much
constexpr double kShortestStart = 1.0 / 360.0;  // one very short frame does not set the average below this

// What one boom keeps between its updates.
struct BoomMotion {
    float car[3] = {};     // the car's position at the last update
    double average = 0.0;  // the average update length in seconds; 0 before the first
    bool second = false;   // the next update is the second one judged

    // Once per update: the car's movement since the last one. `fresh` is false for a boom that is new or was not updated for a while.
    // False when there is no movement to judge by; the game's own target is then used.
    bool Take(const float (&now)[3], double dt, bool fresh, float (&moved)[3]) {
        double square = 0.0;
        for (int i = 0; i < 3; ++i) {
            moved[i] = now[i] - car[i];
            car[i] = now[i];
            square += double(moved[i]) * moved[i];
        }
        if (!fresh || !(dt > 0.0)) {
            average = 0.0;
            return false;
        }
        const double limit = kMostSpeed * dt;
        if (square > limit * limit) return false;
        // Every update weighs the same, whatever its length, so one long frame barely moves the average.
        // It starts from the shorter of the first two updates: one long frame there would set the camera back for a second.
        const double start = std::clamp(dt, kShortestStart, kLongestStart);
        if (!(average > 0.0)) {
            average = start;
            second = true;
        } else if (second) {
            average = std::min(average, start);
            second = false;
        } else
            average += (std::min(dt, kLongestSample) - average) * (1.0 - std::exp(-average / kAverageSeconds));
        return true;
    }
};

// One axis of the game's `out = previous + (target - previous) * k`, where `previous` is the last camera position seen from the car as it
// is now. `moved` is how far the car went along this axis in this update of `dt` seconds. Returns the target to filter towards.
inline float SteadyTarget(float k, float target, float moved, double dt, double average) {
    if (!(k > 0.0f && k < 1.0f) || !(dt > 0.0) || !(average > 0.0)) return target;
    return static_cast<float>(double(target) + double(moved) * (1.0 - average / dt) * (1.0 - double(k)) / double(k));
}

}  // namespace larecomp::camboom

#pragma once
//
// How fast the maps' police dots change color (hooks/ui.cpp, Hook_UiMapBlinkStep). Pure:
// map_blink_test.cpp compiles it alone.
//
// sub_82235068 (the map's update, called once a UI update) adds one to the counter at +452, and a
// police car in pursuit takes its dot's color from that counter modulo 6 (sub_82239B80). On the
// console that is one color every 1/30 s, a cycle of 0.2 s. With one step per update the cycle
// follows the frame rate, and at 144 FPS the colors run together into white.
//
// Steps gives the counter the steps of the console's updates that fit in the time the update
// covers, keeping the fraction for the next one. The time is the game's unscaled one, so slow
// motion and the pause menu leave the flash at its own speed, as they did on the console.
//
#include <cmath>
#include <cstdint>

namespace mc::ui {

class MapBlinkClock {
public:
    static constexpr double kConsoleHz = 30.0;
    // A clock that advances in whole console steps lands a hair to either side of the boundary.
    // An eighth of a step keeps such frame rates from alternating between no step and two.
    static constexpr double kGridGuard = 0.125;
    // A longer update than this (loading, a stall) is one update on the console: one step.
    static constexpr double kLongUpdate = 0.25;

    uint32_t Steps(double seconds) {
        if (!(seconds > 0.0)) return 0;
        if (!(seconds <= kLongUpdate)) {
            owed_ = 0.0;
            return 1;
        }
        owed_ += seconds * kConsoleHz;
        const double steps = std::floor(owed_ + kGridGuard);
        owed_ -= steps;
        return static_cast<uint32_t>(steps);
    }

private:
    double owed_ = 0.0;  // in steps, from -kGridGuard up to just under 1 - kGridGuard
};

}  // namespace mc::ui

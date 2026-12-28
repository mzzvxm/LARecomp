// The body lean traffic cars are drawn with, from the speed change of an update (traffic_lean.cpp), in plain C++ so that
// traffic_lean_test.cpp can check it without the game.
//
// The game draws a traffic car's body rolled and pitched by the change in its velocity over the update. The change comes
// from two positions kept in single precision, divided by the update's length, so at short updates and far from the origin
// the rounding in the positions grows with the frame rate. The game averages that change over a fixed number of frames,
// not over time. At 30 frames a second its average spans a third of a second; at 120 it spans a twelfth, and the car's
// body shakes on every frame.
//
// The rule here keeps the lean the game gives at 30 frames a second and smooths it over time instead of frames. It works
// on the change of velocity the game hands the body: at 30 frames a second (and slower, and in slow motion) the game's own
// value is left alone; faster than that, the change is divided by the update's length, averaged over a fixed time, and
// scaled back to the 30-frames-a-second update. The car's position, its physics, its collisions and its AI are not touched.
#pragma once

#include <cmath>

namespace larecomp::traffic_lean {

constexpr double kReferenceStep = 1.0 / 30.0;  // the update length the game's lean was made for
constexpr double kSmoothingSeconds = 0.15;      // time constant of the average applied at higher frame rates
constexpr double kMostAccel = 200.0;            // metres a second squared; a bigger step is a hit or a teleport

struct Filter {
    double accel[3] = {};
    bool valid = false;

    void Reset() {
        accel[0] = accel[1] = accel[2] = 0.0;
        valid = false;
    }

    // `raw` is the update's speed change in metres a second (velocity minus the update before's velocity), `scaled_step`
    // the update's length after the time scale and `reference` the same at 30 frames a second. Returns false when the game's
    // own value is to be kept (30 frames a second or slower, slow motion, a hitch, a held game, a hit or a teleport).
    bool Apply(double scaled_step, double reference, const float (&raw)[3], float (&out)[3]) {
        out[0] = raw[0];
        out[1] = raw[1];
        out[2] = raw[2];
        if (!(scaled_step > 0.0) || !(reference > 0.0)) {
            Reset();
            return false;
        }
        if (!(scaled_step < reference * 0.999)) {
            Reset();
            return false;
        }
        const double square = double(raw[0]) * raw[0] + double(raw[1]) * raw[1] + double(raw[2]) * raw[2];
        const double limit = kMostAccel * scaled_step;
        if (!(square <= limit * limit)) {
            Reset();
            return false;
        }
        double now[3] = {double(raw[0]) / scaled_step, double(raw[1]) / scaled_step, double(raw[2]) / scaled_step};
        if (!valid) {
            for (int i = 0; i < 3; ++i) accel[i] = now[i];
            valid = true;
        } else {
            const double share = 1.0 - std::exp(-scaled_step / kSmoothingSeconds);
            for (int i = 0; i < 3; ++i) accel[i] += (now[i] - accel[i]) * share;
        }
        for (int i = 0; i < 3; ++i) out[i] = static_cast<float>(accel[i] * reference);
        return true;
    }
};

}  // namespace larecomp::traffic_lean

// The body lean traffic cars are drawn with, from the speed change of an update (traffic_lean.cpp), in plain C++ so that
// traffic_lean_test.cpp can check it without the game.
//
// The game draws a traffic car's body rolled and pitched by the change in its velocity over the update. The velocity is
// the previous update's move through single-precision positions divided by this update's length. The move itself was made
// with the length of the update before that, so when frames are uneven the division does not cancel: the velocity is
// multiplied by the ratio of two old update lengths. The game also averages the change over a fixed number of frames, not
// over time. At 30 frames a second its average spans a third of a second; at 120 it spans a twelfth, and the car's body
// shakes on every frame.
//
// The rule here keeps the lean the game gives at 30 frames a second and smooths it over time instead of frames. It works
// on the velocity the game hands the body: each velocity is multiplied by the ratio of two old update lengths, the change
// between two corrected velocities is divided by the time between them, averaged over a fixed time, and scaled back to
// the 30-frames-a-second update. A run of four nearly equal steps at 30 frames a second or slower is the console's own
// fixed-step case, so the game's value is left alone there; four steps that differ are uneven at any rate and take the
// corrected value. The first three updates after a reset and a hit or teleport pass the game's own value. A change into
// or out of slow motion clears the history. The car's position, its physics, its collisions and its AI are not touched.
#pragma once

#include <cmath>

namespace larecomp::traffic_lean {

constexpr double kReferenceStep = 1.0 / 30.0;  // the update length the game's lean was made for
constexpr double kSmoothingSeconds = 0.15;      // time constant of the average applied by the filter
constexpr double kMostAccel = 200.0;            // metres a second squared; a bigger step is a hit or a teleport
// The console's own update is one 1/30 s step (scaled by the time scale, which is `reference`). Four steps whose longest
// and shortest differ by at most one hundredth of that step (0.33 ms at normal speed) are the same fixed step repeated:
// a fixed 30 Hz timer repeats to float precision, while a late or dropped frame or a jittered step at 25 to 45 Hz differs
// by a millisecond or more.
constexpr double kEvenSpreadFraction = 0.01;
// A step whose ratio to the 30-frames-a-second reference is below this is in slow motion. The threshold leaves room for
// the clock's float rounding at normal speed.
constexpr double kSlowMotionScale = 0.999;
// The average of the four steps being at or above this fraction of the reference is 30 frames a second or slower.
constexpr double kSteadyRateScale = 0.999;

struct Filter {
    double accel[3] = {};
    double velocity[3] = {};  // corrected velocity of the previous sample
    double steps[4] = {};     // recent velocity steps, most recent first
    int samples = 0;          // updates kept since reset, up to four
    bool have_velocity = false, have_accel = false;
    bool slow = false;        // the previous update was in slow motion

    void Reset() {
        for (int i = 0; i < 3; ++i) accel[i] = velocity[i] = 0.0;
        for (int i = 0; i < 4; ++i) steps[i] = 0.0;
        samples = 0;
        have_velocity = have_accel = false;
    }

    // `velocity` is the game's velocity for this update (metres a second), `scaled_step` the update's length after the
    // time scale, `velocity_step` the update length the game divided the positions by (car + 460), and `reference` the
    // same length as `scaled_step` at 30 frames a second under the current time scale. The returned speed change is
    // written to `out` when this returns true. Returns false when the game's own value is to be kept (a fixed-step run
    // at 30 frames a second or slower, the first updates after a reset, a held game, a bad number, a hit or a teleport).
    bool Apply(double scaled_step, double velocity_step, double reference, const float (&velocity_now)[3],
               float (&out)[3]) {
        const bool finite = std::isfinite(scaled_step) && std::isfinite(velocity_step) && std::isfinite(reference) &&
                            std::isfinite(velocity_now[0]) && std::isfinite(velocity_now[1]) &&
                            std::isfinite(velocity_now[2]);
        if (!finite || !(scaled_step > 0.0) || !(velocity_step > 0.0) || !(reference > 0.0)) {
            Reset();
            return false;
        }
        // The time scale is `reference` over the normal 30 fps step; crossing into or out of slow motion starts over.
        const bool slow_now = reference < kReferenceStep * kSlowMotionScale;
        if (slow_now != slow) {
            Reset();
            slow = slow_now;
        }
        const double step = velocity_step;
        for (int i = 3; i > 0; --i) steps[i] = steps[i - 1];
        steps[0] = step;
        if (samples < 4) ++samples;
        // Three steps are needed before both the move's length and the current length are known, one more before two
        // corrected velocities can be compared. Until then the game's own value is kept.
        if (samples < 3) return false;
        const double ratio = steps[0] / steps[2];
        double corrected[3] = {double(velocity_now[0]) * ratio, double(velocity_now[1]) * ratio,
                               double(velocity_now[2]) * ratio};
        if (!have_velocity) {
            for (int i = 0; i < 3; ++i) velocity[i] = corrected[i];
            have_velocity = true;
            return false;
        }
        const double span = 0.5 * (steps[2] + steps[3]);
        if (!(span > 0.0) || !std::isfinite(span)) {
            Reset();
            return false;
        }
        double change[3] = {corrected[0] - velocity[0], corrected[1] - velocity[1], corrected[2] - velocity[2]};
        const double square = change[0] * change[0] + change[1] * change[1] + change[2] * change[2];
        const double limit = kMostAccel * span;
        if (!(square <= limit * limit)) {
            Reset();
            return false;
        }
        double now[3] = {change[0] / span, change[1] / span, change[2] / span};
        if (!have_accel) {
            for (int i = 0; i < 3; ++i) accel[i] = now[i];
            have_accel = true;
        } else {
            const double share = 1.0 - std::exp(-scaled_step / kSmoothingSeconds);
            for (int i = 0; i < 3; ++i) accel[i] += (now[i] - accel[i]) * share;
        }
        for (int i = 0; i < 3; ++i) velocity[i] = corrected[i];
        // Four nearly equal steps at 30 frames a second or slower are the console's fixed-step case: keep the game's
        // own value, bit for bit, while still keeping the history warm for when the steps change.
        if (samples == 4) {
            double low = steps[0], high = steps[0], sum = steps[0];
            for (int i = 1; i < 4; ++i) {
                if (steps[i] < low) low = steps[i];
                if (steps[i] > high) high = steps[i];
                sum += steps[i];
            }
            const double mean = 0.25 * sum;
            if (high - low <= reference * kEvenSpreadFraction && mean >= reference * kSteadyRateScale) return false;
        }
        for (int i = 0; i < 3; ++i) out[i] = static_cast<float>(accel[i] * reference);
        return true;
    }
};

}  // namespace larecomp::traffic_lean

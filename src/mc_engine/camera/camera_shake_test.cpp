// The camera shake's rate without the game: at 30, 60, 100, 165 and an uneven rate the shake must change as often as on the console at
// 30 frames a second and show the value the console shows. Build: the larecomp_camera_shake_test target; exit 0 = passed.
#include "camera_shake_core.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <vector>

using larecomp::camshake::ShakeClock;
using larecomp::camshake::ShakeTakesNewValue;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what, double value) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED %s (%g)\n", what, value);
}

struct Run {
    double changes_per_second = 0.0;
    double worst_lag = 0.0;    // how long after a console step its value appears, seconds
    double worst_frame = 0.0;  // the longest update, seconds
};

// The generator stands for the game's: what an update draws is its own game time, so the value held says when it was drawn.
template <class Dt>
Run Drive(Dt dt_of, double seconds) {
    ShakeClock clock;
    double t = 0.0, held = -1.0;
    int changes = 0;
    Run r;
    for (int i = 0; t < seconds; ++i) {
        const double dt = dt_of(i);
        t += dt;
        r.worst_frame = std::max(r.worst_frame, dt);
        if (ShakeTakesNewValue(clock, dt, dt)) {
            held = t;
            ++changes;
        }
        // The console step that is current at t started here (the first value is taken at the first update).
        const double first = dt_of(0);
        const double step = first + std::floor((t - first) * 30.0 + 0.001) / 30.0;
        r.worst_lag = std::max(r.worst_lag, step - held);
    }
    r.changes_per_second = changes / t;
    return r;
}

}  // namespace

int main() {
    const float f30 = 1.0f / 30.0f;  // the game's step is a float

    // At the console's rate, and below it, every update draws its own value, as the game does.
    for (const double fps : {30.0, 20.0, 29.97}) {
        ShakeClock c;
        const double dt = fps == 30.0 ? double(f30) : 1.0 / fps;
        int taken = 0;
        for (int i = 0; i < 3000; ++i) taken += ShakeTakesNewValue(c, dt, dt) ? 1 : 0;
        Check(taken == 3000, "at or under 30 updates a second every update is new", taken);
    }

    for (const double fps : {60.0, 100.0, 165.0}) {
        const double dt = double(float(1.0 / fps));
        const Run r = Drive([dt](int) { return dt; }, 20.0);
        Check(std::fabs(r.changes_per_second - 30.0) < 0.3, "30 changes a second", r.changes_per_second);
        Check(r.worst_lag < r.worst_frame + 1e-6, "a console step's value is up within one frame", r.worst_lag);
    }

    // Uneven frames, 4 to 25 ms.
    std::srand(7);
    std::vector<double> dts;
    for (int i = 0; i < 20000; ++i) dts.push_back(0.004 + 0.021 * (std::rand() / double(RAND_MAX)));
    const Run r = Drive([&dts](int i) { return dts[size_t(i)]; }, 100.0);
    Check(std::fabs(r.changes_per_second - 30.0) < 0.5, "30 changes a second with uneven frames", r.changes_per_second);
    Check(r.worst_lag < r.worst_frame + 1e-6, "up within one frame with uneven frames", r.worst_lag);

    // No time passing (a pause) leaves the game's behaviour.
    ShakeClock c;
    ShakeTakesNewValue(c, 0.01, 0.01);
    Check(ShakeTakesNewValue(c, 0.0, 0.01), "no time step: the game's own value", 0.0);

    // A 30 frame limit with frames a millisecond early or late: every update is new.
    {
        ShakeClock j;
        int taken = 0;
        for (int i = 0; i < 3000; ++i) {
            const double dt = double(f30) + (std::rand() / double(RAND_MAX) - 0.5) * 0.002;
            taken += ShakeTakesNewValue(j, dt, dt) ? 1 : 0;
        }
        Check(taken == 3000, "a 30 limit with jitter: every update is new", taken);
    }

    // Slow motion: the game's time step shrinks, the frames do not. The jolts stay 30 a second of real time.
    for (const double fps : {30.0, 60.0}) {
        for (const double scale : {0.5, 0.25}) {
            ShakeClock s;
            const double real = double(float(1.0 / fps));
            int taken = 0;
            const int updates = int(10 * fps);
            for (int i = 0; i < updates; ++i) taken += ShakeTakesNewValue(s, real * scale, real) ? 1 : 0;
            Check(std::abs(taken - 300) <= 1, "slow motion: 30 changes a real second", taken / 10.0);
        }
    }

    // camera_shake_scale at 0 is the game's own Camera Shake option off: the camera's flag +89 reads clear during an update, and the byte
    // before it, the Idle Camera option, is never touched.
    for (const double scale : {0.0, 0.6, 1.0}) {
        for (const int option : {1, 0}) {
            uint8_t flags[2] = {1, uint8_t(option)};  // +88, +89
            {
                const larecomp::camshake::ShakeFlagOff off(flags[1], scale);
                const int seen = scale == 0.0 ? 0 : option;
                Check(flags[1] == seen, "the flag during an update", scale);
                Check(flags[0] == 1, "the event cameras stay", scale);
                const larecomp::camshake::ShakeFlagOff nested(flags[1], scale);
                Check(flags[1] == seen, "the flag during a nested update", scale);
            }
            Check(flags[1] == option && flags[0] == 1, "the flag is put back", scale);
        }
    }

    // The generator's position offset follows the setting: nothing at 0, the console's at 1.
    for (const double scale : {0.0, 0.6, 1.0}) {
        float offset[4] = {0.5f, 0.012f, -0.007f, 0.003f};
        larecomp::camshake::ScaleShakeOffset(offset, scale);
        const float s = static_cast<float>(scale);
        Check(offset[0] == 0.5f, "the lane outside the position is left", offset[0]);
        Check(std::fabs(offset[1] - 0.012f * s) < 1e-9f && std::fabs(offset[2] + 0.007f * s) < 1e-9f &&
                  std::fabs(offset[3] - 0.003f * s) < 1e-9f,
              "the position offset is scaled", scale);
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

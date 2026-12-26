// Traffic cars' drawn position without the game. A car whose drawn position is two updates' worth late must still move by this
// update's step when frames are uneven, and exactly where the game has it when they are steady. Build: the larecomp_traffic_step_test
// target; exit 0 = passed.
#include "traffic_step_core.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

using larecomp::traffic_step::DrawOffset;
using larecomp::traffic_step::FreshRoot;
using larecomp::traffic_step::Steps;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what, double value) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED %s (%g)\n", what, value);
}

struct Result {
    double worst = 0.0;       // metres: |drawn movement - speed x this step|
    double worst_game = 0.0;  // the same for the game's own position
    double offset = 0.0;      // metres: drawn against the game's position, at most, over the last second
};

// A car at `speed`: the game's position after update n is where it was after update n-1's time, and the position it is drawn from is
// the game's position of the update before that one.
Result Drive(double speed, int updates, const std::function<double(int)>& step, const std::function<void(int, double)>& seen = {},
             const std::function<double(int)>& scale = {}) {
    Steps steps;
    float previous[3] = {}, now[3] = {};
    double true_z = 0.0, last_drawn = 0.0, last_game = 0.0, dt_before = 0.0;
    Result r;
    for (int n = 0; n < updates; ++n) {
        const double real = step(n);  // the length before the time scale
        const double dt = real * (scale ? scale(n) : 1.0);
        true_z += speed * dt_before;  // the step of the update before
        dt_before = dt;
        previous[2] = now[2];
        now[2] = static_cast<float>(true_z);
        steps.Take(dt, real);
        float add[3];
        DrawOffset(now, previous, steps, add);
        const float root[3] = {0.0f, -0.025f, previous[2]};  // what the game wrote for this frame
        const double drawn = FreshRoot(root, previous) ? double(root[2]) + add[2] : double(root[2]);
        if (n > 3) {
            r.worst = std::max(r.worst, std::abs((drawn - last_drawn) - speed * dt));
            if (seen) seen(n, std::abs((drawn - last_drawn) - speed * dt));
            r.worst_game = std::max(r.worst_game, std::abs((previous[2] - last_game) - speed * dt));
            if (n > updates - 60) r.offset = std::max(r.offset, std::abs(double(add[2])));
        }
        last_drawn = drawn;
        last_game = previous[2];
    }
    return r;
}

double Uneven(int n, double low, double high) {
    const unsigned x = static_cast<unsigned>(n) * 2654435761u;
    return low + (high - low) * ((x >> 16) % 1000) / 999.0;
}

}  // namespace

int main() {
    const double speed = 30.0;  // metres a second
    for (double fps : {30.0, 45.0, 60.0, 120.0}) {
        const Result r = Drive(speed, 600, [&](int) { return 1.0 / fps; });
        Check(r.offset < 0.001, "steady frames leave the car where the game has it", r.offset);
        Check(r.worst < 0.002, "steady frames move evenly", r.worst);
    }
    // 40 to 58 frames a second, uneven.
    {
        const Result r = Drive(speed, 1200, [](int n) { return Uneven(n, 1.0 / 58.0, 1.0 / 40.0); });
        Check(r.worst_game > 0.15, "the late position is uneven without the rule", r.worst_game);
        Check(r.worst < 0.02, "40 to 58 uneven", r.worst);
    }
    // A 60 limit and a 120 one that miss: every third frame long, and every other one. Two steps in a row the same length apart
    // happen to hide the lateness, so the second case only shows the rule does no harm.
    for (double base : {1.0 / 60.0, 1.0 / 120.0}) {
        const Result third = Drive(speed, 1200, [&](int n) { return base + (n % 3 == 0 ? 0.002 : 0.0); });
        Check(third.worst_game > 0.05, "every third frame long is uneven without the rule", third.worst_game);
        Check(third.worst < 0.005, "every third frame long", third.worst);
        const Result other = Drive(speed, 1200, [&](int n) { return base + (n % 2 ? 0.002 : 0.0); });
        Check(other.worst < 0.005, "alternating frames", other.worst);
    }
    // A minute of slow, uneven frames, then a steady 60: back where the game has it.
    {
        const Result r = Drive(speed, 1800 + 600, [](int n) { return n < 1800 ? Uneven(n, 0.022, 0.045) : 1.0 / 60.0; });
        Check(r.offset < 0.001, "settles after slow frames", r.offset);
    }
    // And soon: a second after the frames are steady again it moves evenly, whatever it was before.
    for (double slow : {0.022, 0.033, 0.066}) {
        double late = 0.0;
        Drive(speed, 900 + 120, [&](int n) { return n < 900 ? Uneven(n, 0.7 * slow, 1.3 * slow) : 1.0 / 60.0; },
              [&](int n, double error) {
                  if (n >= 960) late = std::max(late, error);
              });
        Check(late < 0.005, "moves evenly a second after slow frames", late);
    }
    // Slow motion, at once and eased: steady frames stay where the game has them at every time scale, on the way in and out.
    for (double ease : {0.0, 30.0}) {
        for (double slow : {0.5, 0.25}) {
            const auto scale = [&](int n) {
                const double in = ease > 0.0 ? std::clamp((n - 200) / ease, 0.0, 1.0) : (n >= 200 ? 1.0 : 0.0);
                const double out = ease > 0.0 ? std::clamp((n - 400) / ease, 0.0, 1.0) : (n >= 400 ? 1.0 : 0.0);
                return 1.0 + (slow - 1.0) * (in - out);
            };
            double most = 0.0;
            Steps steps;
            float previous[3] = {}, now[3] = {};
            double z = 0.0, dt_before = 0.0;
            for (int n = 0; n < 600; ++n) {
                z += speed * dt_before;
                dt_before = scale(n) / 60.0;
                previous[2] = now[2];
                now[2] = static_cast<float>(z);
                steps.Take(dt_before, 1.0 / 60.0);
                float add[3];
                DrawOffset(now, previous, steps, add);
                if (n > 3) most = std::max(most, std::abs(double(add[2])));
            }
            Check(most < 0.001, "a time scale is not an uneven frame", most);
        }
    }
    // And uneven frames in slow motion still move evenly.
    {
        const Result r = Drive(speed, 1200, [](int n) { return Uneven(n, 1.0 / 58.0, 1.0 / 40.0); }, {}, [](int) { return 0.25; });
        Check(r.worst < 0.006, "40 to 58 uneven at a quarter speed", r.worst);
    }
    // A car put somewhere else, a held game and a hitch.
    {
        Steps steps;
        steps.Take(1.0 / 60.0, 1.0 / 60.0);
        steps.Take(1.0 / 60.0, 1.0 / 60.0);
        steps.Take(1.0 / 40.0, 1.0 / 40.0);
        const float a[3] = {0, 0, 0}, far[3] = {0, 0, 50};
        float add[3];
        Check(!DrawOffset(far, a, steps, add) && add[2] == 0.0f, "a jump is left alone", add[2]);
        steps.Take(0.0, 0.0);
        const float near[3] = {0, 0, 0.5f};
        Check(!DrawOffset(near, a, steps, add) && add[2] == 0.0f, "a held game is left alone", add[2]);
        steps.Take(1.0 / 60.0, 1.0 / 60.0);
        Check(!DrawOffset(near, a, steps, add) && add[2] == 0.0f, "and so is the first update after it", add[2]);
    }
    {
        const Result r = Drive(speed, 600, [](int n) { return n == 300 ? 0.25 : 1.0 / 60.0; });
        Check(r.worst < speed * 0.16, "a hitch is bounded", r.worst);
        Check(r.offset < 0.01, "and forgotten", r.offset);
    }
    // Only a root the game has just written is corrected: not one already moved, one of an older update or another car's.
    {
        const float previous[3] = {100.0f, 20.0f, 200.0f};
        const float fresh[3] = {100.0f, 19.975f, 200.0f};
        const float moved[3] = {100.0f, 19.975f, 200.02f};
        const float older[3] = {99.5f, 19.975f, 200.0f};
        const float other[3] = {100.0f, 23.0f, 200.0f};
        Check(FreshRoot(fresh, previous), "a fresh root", 0);
        Check(!FreshRoot(moved, previous), "a corrected root is not corrected again", 0);
        Check(!FreshRoot(older, previous), "an older root is left alone", 0);
        Check(!FreshRoot(other, previous), "another thing's root is left alone", 0);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

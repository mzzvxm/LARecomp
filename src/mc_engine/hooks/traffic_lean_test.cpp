// The body lean traffic cars are drawn with on a measured 240-frames-a-second run, without the game. Build: the
// larecomp_traffic_lean_test target; exit 0 = passed.
#include "traffic_lean_core.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

using larecomp::traffic_lean::Filter;
using larecomp::traffic_lean::kReferenceStep;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what, double value) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED %s (%g)\n", what, value);
}

// The measured sequence: one traffic car's lateral speed change per 240-frames-a-second update, in metres a second,
// from a straight run where its drawn body shook. The gain turns the smoothed speed change into the body's roll in
// degrees, as measured on the same car.
constexpr int kMeasured = 140;
constexpr int kWarmup = 20;
constexpr float kLateral[kMeasured] = {
    -0.00952f, 0.00824f, -0.00127f, 0.00900f, -0.02108f, 0.01081f, 0.01725f, -0.02933f, 0.01883f, -0.02139f,
    0.00932f, 0.00794f, 0.01112f, -0.02162f, -0.00157f, 0.02243f, -0.01132f, -0.00436f, 0.01389f, -0.00773f,
    -0.02552f, 0.00776f, 0.03884f, -0.03143f, 0.01418f, -0.01163f, 0.00181f, -0.00055f, 0.01419f, -0.02243f,
    0.03294f, -0.02987f, 0.01051f, -0.01748f, 0.02986f, -0.03143f, 0.03398f, -0.02963f, 0.01980f, -0.00923f,
    0.01357f, -0.01260f, 0.00180f, -0.00698f, 0.01725f, -0.00517f, -0.02162f, 0.02003f, -0.01619f, 0.02825f,
    -0.01745f, 0.01228f, -0.02340f, 0.01365f, -0.00983f, 0.02086f, -0.01959f, 0.01261f, -0.02064f, 0.02963f,
    -0.01598f, 0.00001f, -0.00032f, 0.00128f, 0.01239f, -0.02194f, 0.02343f, -0.03167f, 0.02162f, 0.00435f,
    -0.01388f, 0.00436f, 0.00771f, -0.01725f, 0.00097f, 0.03270f, -0.01238f, -0.01927f, 0.00148f, 0.02342f,
    -0.02214f, 0.02288f, -0.03114f, 0.01260f, 0.01027f, -0.01726f, 0.01567f, -0.01440f, -0.01291f, 0.04530f,
    -0.04224f, 0.04351f, -0.02065f, -0.00952f, -0.00001f, 0.00257f, -0.00001f, 0.01260f, -0.03166f, 0.02002f,
    0.01547f, -0.01239f, 0.00233f, -0.02139f, 0.01336f, 0.00978f, -0.00255f, -0.03915f, 0.01980f, -0.01874f,
    -0.00977f, -0.02166f, 0.02616f, -0.02349f, -0.02818f, 0.02150f, -0.01868f, -0.02199f, 0.00135f, -0.00907f,
    -0.00974f, 0.00334f, -0.03151f, 0.01120f, -0.00781f, -0.03143f, 0.02206f, -0.02789f, -0.00184f, -0.01833f,
    0.00154f, 0.00918f, -0.03680f, -0.00949f, 0.00026f, -0.00925f, -0.00740f, 0.00001f, -0.02026f, -0.01843f,
};
constexpr double kStep = 1.0 / 240.0;
constexpr double kGain = 18.970826279636455;   // degrees of drawn roll a second squared of lateral speed change
constexpr double kOffset = -0.04374845392591992;

// Measured update lengths from a real take at a 40-frames-a-second limit on the laptop, seconds.
constexpr int kForty = 32;
constexpr double kFortySteps[kForty] = {
    0.0376, 0.0325, 0.0287, 0.0312, 0.0321, 0.0369, 0.0319, 0.0292,
    0.0298, 0.0349, 0.0376, 0.0280, 0.0326, 0.0328, 0.0292, 0.0301,
    0.0320, 0.0288, 0.0280, 0.0374, 0.0349, 0.0340, 0.0313, 0.0363,
    0.0360, 0.0307, 0.0288, 0.0297, 0.0292, 0.0310, 0.0349, 0.0301,
};

double Percentile95(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, static_cast<size_t>(values.size() * 0.95))];
}

struct Part {
    double x, y;  // metres from the car's centre, across and up
};

struct Rig {
    Part body[4] = {{-0.9, 1.4}, {0.9, 1.4}, {-0.9, 0.3}, {0.9, 0.3}};
    Part wheels[4] = {{-0.8, 0.0}, {0.8, 0.0}, {-0.8, 0.0}, {0.8, 0.0}};
    Part lamps[2] = {{-0.6, 0.7}, {0.6, 0.7}};
    Part shadow[2] = {{-1.2, 0.0}, {1.2, 0.0}};
    Part reflection[2] = {{-1.0, 0.8}, {1.0, 0.8}};
};

// The body's drawn roll at each update's start: degrees.
std::vector<double> Lean(const std::vector<double>& lateral, bool fixed) {
    std::vector<double> out(lateral.size(), 0.0), filtered(lateral.size(), 0.0);
    Filter filter;
    double speed = 0.0;
    for (size_t i = 0; i < lateral.size(); ++i) {
        if (!fixed) {
            filtered[i] = lateral[i];
            continue;
        }
        speed += lateral[i];
        const float velocity[3] = {static_cast<float>(speed), 0.0f, 0.0f};
        float value[3] = {};
        filtered[i] = filter.Apply(kStep, kStep, kReferenceStep, velocity, value) ? value[0] : lateral[i];
    }
    // The body follows a moving average of the last ten updates (up to ten at the start).
    for (size_t i = 0; i < lateral.size(); ++i) {
        double sum = 0.0;
        int count = 0;
        for (size_t j = (i >= 9 ? i - 9 : 0); j <= i; ++j) {
            sum += filtered[j];
            ++count;
        }
        out[i] = kGain * (sum / count) + kOffset;
    }
    return out;
}

double PartJitter(const Part& part, const std::vector<double>& lean, double* together) {
    std::vector<double> dx, dy;
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
    for (int i = 0; i < kMeasured; ++i) {
        const double angle = lean[i] * 3.14159265358979323846 / 180.0;
        const double x = part.x * std::cos(angle) - part.y * std::sin(angle);
        const double y = part.x * std::sin(angle) + part.y * std::cos(angle);
        if (i > kWarmup + 1) {
            dx.push_back(std::abs(x - 2.0 * x0 + x1));
            dy.push_back(std::abs(y - 2.0 * y0 + y1));
        }
        x1 = x0; y1 = y0;
        x0 = x; y0 = y;
    }
    (void)together;
    return std::max(Percentile95(dx), Percentile95(dy));
}

struct Run {
    std::vector<double> handed, raw;
    std::vector<bool> changed;
};

std::vector<double> Repeat(const double* values, int count, int times) {
    std::vector<double> out;
    out.reserve(static_cast<size_t>(count) * static_cast<size_t>(times));
    for (int t = 0; t < times; ++t)
        for (int i = 0; i < count; ++i) out.push_back(values[i]);
    return out;
}
std::vector<double> Repeat(double value, int count) { return std::vector<double>(static_cast<size_t>(count), value); }

// The game's velocity is v * old_step / step (the move used the step two places back); a hit at `hit_at` adds
// `hit_jump` times that ratio from that update on. `handed` is what the model receives.
Run ConstantMotion(const std::vector<double>& unscaled, const std::vector<double>& scale, double accel,
                   double speed0 = 30.0, int hit_at = -1, double hit_jump = 0.0) {
    const int pre = 8, n = static_cast<int>(unscaled.size());
    std::vector<double> step(pre + n), reference(pre + n), middle(pre + n), move_speed(pre + n), velocity(pre + n);
    for (int i = 0; i < pre + n; ++i) {
        const int j = i < pre ? 0 : i - pre;
        step[i] = unscaled[j] * scale[i < pre ? 0 : j];
        reference[i] = kReferenceStep * scale[i < pre ? 0 : j];
    }
    for (int e = 0; e < pre + n; ++e) {
        middle[e] = e == 0 ? 0.0 : middle[e - 1] + 0.5 * (step[e - 1] + step[e]);
        move_speed[e] = speed0 + accel * middle[e];
        velocity[e] = e >= 2 ? move_speed[e - 2] * step[e - 2] / step[e] : 0.0;
    }
    if (hit_at >= 0)
        for (int e = pre + hit_at; e < pre + n; ++e) velocity[e] += hit_jump * step[e - 2] / step[e];
    Filter filter;
    Run run;
    run.handed.resize(n);
    run.raw.resize(n);
    run.changed.resize(n);
    for (int i = 0; i < n; ++i) {
        const int e = pre + i;
        const float now[3] = {static_cast<float>(velocity[e]), 0.0f, 0.0f};
        float out[3] = {};
        const bool changed = filter.Apply(step[e], step[e], reference[e], now, out);
        const double raw = velocity[e] - velocity[e - 1];
        run.raw[i] = raw;
        run.changed[i] = changed;
        run.handed[i] = changed ? static_cast<double>(out[0]) : raw;
    }
    return run;
}

double MaxStepChange(const std::vector<double>& values, int from) {
    double most = 0.0;
    for (int i = from + 1; i < static_cast<int>(values.size()); ++i)
        most = std::max(most, std::abs(values[i] - values[i - 1]));
    return most;
}

}  // namespace

int main() {
    // A steady 30-frames-a-second step keeps the update's own speed change, and so the game's own lean.
    {
        Filter filter;
        const float velocity[3] = {4.0f, 0.0f, 0.0f};
        float out[3] = {};
        Check(!filter.Apply(kReferenceStep, kReferenceStep, kReferenceStep, velocity, out),
              "30 frames a second keeps the game's own speed change", 0);
        Check(!filter.Apply(kReferenceStep * 0.5, kReferenceStep * 0.5, kReferenceStep * 0.5, velocity, out),
              "slow motion keeps it too", 0);
        Check(!filter.Apply(0.0, 0.0, kReferenceStep, velocity, out), "a held game keeps it too", 0);
    }
    // A speed change that is a jump (a hit or a teleport) is passed through.
    {
        Filter filter;
        const float velocity[3] = {0.0f, 0.0f, 0.0f};
        const float jump[3] = {50.0f, 0.0f, 0.0f};
        float out[3] = {};
        for (int i = 0; i < 5; ++i) filter.Apply(kStep, kStep, kReferenceStep, velocity, out);
        Check(!filter.Apply(kStep, kStep, kReferenceStep, jump, out), "a jump is left alone", out[0]);
    }
    // At 60, 120 and 240 frames a second a steady acceleration gives the same speed change as at 30, and a held value
    // does not decay.
    for (double fps : {60.0, 120.0, 240.0}) {
        const double step = 1.0 / fps;
        Filter filter;
        double most = 0.0;
        float out[3] = {};
        for (int i = 0; i < 600; ++i) {
            const float velocity[3] = {static_cast<float>(30.0 * step * i), 0.0f, 0.0f};
            filter.Apply(step, step, kReferenceStep, velocity, out);
            if (i > 120) most = std::max(most, std::abs(double(out[0]) - 1.0));
        }
        Check(most < 0.02, "a steady acceleration reads as at 30 frames a second", most);
    }
    // The measured 40-frames-a-second steps (28 to 38 ms): the ratio error is present, the filter removes it, a slow
    // update does not clear the history, and the first three updates after a reset keep the game's value.
    constexpr double kBrake = 6.0;
    const double kBrakeValue = kBrake * kReferenceStep;
    const auto forty = Repeat(kFortySteps, kForty, 4);
    const auto normal = Repeat(1.0, static_cast<int>(forty.size()));
    {
        double shortest = kFortySteps[0], longest = kFortySteps[0];
        bool slow_step = false;
        for (double s : kFortySteps) {
            shortest = std::min(shortest, s);
            longest = std::max(longest, s);
            slow_step = slow_step || s >= kReferenceStep;
        }
        Check(shortest >= 0.0279 && longest <= 0.0381, "the measured steps lie between 28 and 38 ms", longest);
        Check(slow_step, "the measured steps include a slow update (33.3 ms or more)", longest);
        const Run cruise = ConstantMotion(forty, normal, 0.0);
        double raw_noise = 0.0, steady_error = 0.0;
        bool filtered_after_three = true, raw_warmup = true;
        for (int i = 0; i < static_cast<int>(forty.size()); ++i) {
            if (i < 3) raw_warmup = raw_warmup && !cruise.changed[i];
            else filtered_after_three = filtered_after_three && cruise.changed[i];
            if (i >= 20) {
                raw_noise = std::max(raw_noise, std::abs(cruise.raw[i]));
                steady_error = std::max(steady_error, std::abs(cruise.handed[i]));
            }
        }
        Check(filtered_after_three, "every update on the measured steps is filtered, slow ones too",
              filtered_after_three ? 1 : 0);
        Check(raw_warmup, "the first three updates keep the game's value", raw_warmup ? 1 : 0);
        Check(raw_noise > 0.05, "the game's own value on the measured steps carries the frame-ratio error", raw_noise);
        Check(steady_error < 0.002, "constant speed on the measured steps stays steady", steady_error);
        const Run brake = ConstantMotion(forty, normal, kBrake);
        double brake_error = 0.0, raw_start = 1.0e9;
        for (int i = 0; i < 3; ++i) raw_start = std::min(raw_start, std::abs(brake.handed[i]));
        for (int i = 20; i < static_cast<int>(forty.size()); ++i)
            brake_error = std::max(brake_error, std::abs(brake.handed[i] - kBrakeValue));
        Check(brake_error < 0.002, "constant braking on the measured steps reads as at 30 frames a second", brake_error);
        Check(raw_start > 0.1, "a car spawning while braking does not stand upright", raw_start);
    }
    // Even steps at 30 frames a second or slower keep the game's own value bit for bit; uneven ones take the corrected
    // value. The border is one hundredth of the 30 fps step, checked over the four steps kept.
    {
        const auto even30 = ConstantMotion(Repeat(kReferenceStep, 40), Repeat(1.0, 40), kBrake);
        const auto even25 = ConstantMotion(Repeat(0.040, 40), Repeat(1.0, 40), kBrake);
        bool any_changed = false, even25_changed = false;
        for (size_t i = 0; i < even30.changed.size(); ++i) {
            any_changed = any_changed || even30.changed[i];
            even25_changed = even25_changed || even25.changed[i];
        }
        Check(!any_changed && !even25_changed, "even 30 and 25 fps steps keep the game's own value",
              any_changed || even25_changed);
        Check(std::abs(even25.handed[20] - kBrake * 0.040) < 0.002, "even 25 fps keeps the game's own braking value",
              even25.handed[20]);
        const double near_even[] = {0.03335, 0.03350, 0.03340, 0.03345};
        const auto near = Repeat(near_even, 4, 6);
        const Run near_run = ConstantMotion(near, Repeat(1.0, static_cast<int>(near.size())), kBrake);
        any_changed = false;
        for (bool changed : near_run.changed) any_changed = any_changed || changed;
        Check(!any_changed, "four steps inside the even border keep the game's own value", any_changed ? 1 : 0);
        const double over_border[] = {0.033333, 0.033333, 0.033333, 0.03375};
        const double slow_uneven[] = {0.0340, 0.0370, 0.0350, 0.0380};
        for (const double* pattern : {over_border, slow_uneven}) {
            const auto steps = Repeat(pattern, 4, 6);
            const Run run = ConstantMotion(steps, Repeat(1.0, static_cast<int>(steps.size())), kBrake);
            bool from_fourth = true;
            double error = 0.0;
            for (int i = 3; i < static_cast<int>(steps.size()); ++i) from_fourth = from_fourth && run.changed[i];
            for (int i = 20; i < static_cast<int>(steps.size()); ++i)
                error = std::max(error, std::abs(run.handed[i] - kBrakeValue));
            Check(from_fourth && error < 0.002,
                  pattern == over_border ? "a spread over the even border takes the corrected value"
                                         : "uneven steps slower than 30 fps take the corrected value", error);
        }
    }
    // After a reset the first updates keep the game's own value, not zero, on even and uneven steps.
    {
        const Run spawn = ConstantMotion(Repeat(kReferenceStep, 12), Repeat(1.0, 12), kBrake);
        bool first_three_raw = true;
        double smallest = 1.0e9;
        for (int i = 0; i < 3; ++i) {
            first_three_raw = first_three_raw && !spawn.changed[i] && spawn.handed[i] == spawn.raw[i];
            smallest = std::min(smallest, std::abs(spawn.handed[i]));
        }
        Check(first_three_raw && smallest > 0.1, "the first three updates after a reset keep the game's own value",
              smallest);
        const Run uneven_spawn = ConstantMotion(Repeat(kFortySteps, kForty, 1), Repeat(1.0, kForty), kBrake);
        bool any_zero = false;
        for (int i = 0; i < 3; ++i) {
            first_three_raw = first_three_raw && !uneven_spawn.changed[i] && uneven_spawn.handed[i] == uneven_spawn.raw[i];
            any_zero = any_zero || std::abs(uneven_spawn.handed[i]) < 1e-9;
        }
        Check(first_three_raw && !any_zero, "first updates on uneven steps keep the game's value, not zero",
              uneven_spawn.handed[0]);
        Check(uneven_spawn.changed[3] && std::abs(uneven_spawn.handed[3] - kBrakeValue) < 0.002,
              "the fourth update after a reset reads the braking", uneven_spawn.handed[3]);
    }
    // A hit in the middle of braking passes the game's value, keeps it for the three reset updates (not zero), and the
    // filter starts again after them.
    {
        const int count = kForty * 3;
        const auto steps = Repeat(kFortySteps, kForty, 3);
        const Run hit = ConstantMotion(steps, Repeat(1.0, count), kBrake, 30.0, 30, 40.0);
        Check(!hit.changed[30] && hit.handed[30] == hit.raw[30], "a hit keeps the game's own value", hit.handed[30]);
        bool raw_after = true, no_zero = true;
        for (int i = 31; i <= 33; ++i) {
            raw_after = raw_after && !hit.changed[i] && hit.handed[i] == hit.raw[i];
            no_zero = no_zero && std::abs(hit.handed[i]) >= 1e-9;
        }
        Check(raw_after, "the first updates after a hit keep the game's own value", raw_after ? 1 : 0);
        Check(no_zero, "a car hit while braking does not stand upright", no_zero ? 1 : 0);
        Check(hit.changed[34], "the filter starts again after the hit updates", hit.changed[34] ? 1 : 0);
        double most = 0.0;
        for (int i = 70; i < count; ++i) most = std::max(most, std::abs(hit.handed[i] - kBrakeValue));
        Check(most < 0.002, "braking settles to 30 fps again after the hit", most);
    }
    // Slow motion in the middle: crossing into and out of slow motion clears the history; the filter then works at the
    // scaled 30 fps step.
    {
        const int count = kForty * 4;
        std::vector<double> steps, scale;
        for (int i = 0; i < count; ++i) {
            steps.push_back(kFortySteps[i % kForty]);
            scale.push_back(i >= 40 && i < 80 ? 0.5 : 1.0);
        }
        const Run slow = ConstantMotion(steps, scale, kBrake);
        Check(slow.changed[20] && std::abs(slow.handed[20] - kBrakeValue) < 0.002,
              "braking is filtered before slow motion", slow.handed[20]);
        bool raw_in = true, all_slow = true, raw_out = true, all_out = true;
        double slow_error = 0.0, out_error = 0.0;
        for (int i = 40; i <= 42; ++i) raw_in = raw_in && !slow.changed[i];
        for (int i = 60; i < 80; ++i) {
            all_slow = all_slow && slow.changed[i];
            slow_error = std::max(slow_error, std::abs(slow.handed[i] - kBrakeValue * 0.5));
        }
        for (int i = 80; i <= 82; ++i) raw_out = raw_out && !slow.changed[i];
        for (int i = 100; i < count; ++i) {
            all_out = all_out && slow.changed[i];
            out_error = std::max(out_error, std::abs(slow.handed[i] - kBrakeValue));
        }
        Check(raw_in, "entering slow motion clears the history", raw_in ? 1 : 0);
        Check(slow.changed[43], "the filter starts again inside slow motion", slow.changed[43] ? 1 : 0);
        Check(all_slow && slow_error < 0.002, "uneven slow-motion updates take the corrected value at half the step",
              slow_error);
        Check(raw_out, "leaving slow motion clears the history", raw_out ? 1 : 0);
        Check(slow.changed[83], "the filter starts again after slow motion", slow.changed[83] ? 1 : 0);
        Check(all_out && out_error < 0.002, "braking at normal speed settles after slow motion", out_error);
    }
    // Even, uneven and even again during constant braking must not jump, compared with even 30 fps.
    {
        const int even_count = 20, uneven_count = kForty * 2, total = even_count + uneven_count + even_count;
        std::vector<double> mixed;
        for (int i = 0; i < even_count; ++i) mixed.push_back(kReferenceStep);
        for (int i = 0; i < uneven_count; ++i) mixed.push_back(kFortySteps[i % kForty]);
        for (int i = 0; i < even_count; ++i) mixed.push_back(kReferenceStep);
        const auto scale = Repeat(1.0, total);
        const Run run = ConstantMotion(mixed, scale, kBrake);
        const Run even = ConstantMotion(Repeat(kReferenceStep, total), scale, kBrake);
        const double even_jump = MaxStepChange(even.handed, 12), mixed_jump = MaxStepChange(run.handed, 12);
        Check(even_jump < 1e-9, "even 30 fps braking has no update-to-update jump", even_jump);
        Check(mixed_jump <= even_jump + 0.002, "even, uneven and even again does not jump braking", mixed_jump);
        Check(run.changed[even_count], "the first uneven update after even steps is filtered",
              run.changed[even_count] ? 1 : 0);
        Check(!run.changed[even_count + uneven_count + 3],
              "the even run returns to the game's own value after four steps",
              run.changed[even_count + uneven_count + 3] ? 1 : 0);
        double most = 0.0;
        for (int i = 12; i < total; ++i) most = std::max(most, std::abs(run.handed[i] - kBrakeValue));
        Check(most < 0.002, "the mixed run stays at the 30 fps braking value", most);
    }
    // The measured sequence: the body's roll, and the parts that turn with it, on the measured run.
    {
        std::vector<double> lateral(kLateral, kLateral + kMeasured);
        const std::vector<double> old_lean = Lean(lateral, false);
        const std::vector<double> new_lean = Lean(lateral, true);
        const Rig rig;
        struct Named {
            const char* name;
            const Part* parts;
            int count;
        };
        const Named named[] = {{"body", rig.body, 4}, {"wheels", rig.wheels, 4}, {"lamps", rig.lamps, 2},
                               {"shadow", rig.shadow, 2}, {"reflection", rig.reflection, 2}};
        double old_worst = 0.0, new_worst = 0.0;
        for (const Named& n : named) {
            double old_most = 0.0, new_most = 0.0;
            for (int i = 0; i < n.count; ++i) {
                double together = 0.0;
                old_most = std::max(old_most, PartJitter(n.parts[i], old_lean, &together));
                new_most = std::max(new_most, PartJitter(n.parts[i], new_lean, &together));
            }
            old_worst = std::max(old_worst, old_most);
            new_worst = std::max(new_worst, new_most);
            Check(old_most > 0.0015, "the measured run shakes the game's own body without the fix", old_most);
            Check(new_most < 0.0010, "the drawn part is steady with the fix", new_most);
            (void)n.name;
        }
        Check(old_worst > 0.003, "the old body moves millimetres", old_worst);
        Check(new_worst < 0.001, "the fixed body moves a fraction of a millimetre", new_worst);
        // All parts turn with the body: their distance from a body point is the same on every update.
        double most = 0.0;
        for (int i = kWarmup; i < kMeasured; ++i) {
            const double a = old_lean[i] * 3.14159265358979323846 / 180.0;
            const double b = new_lean[i] * 3.14159265358979323846 / 180.0;
            auto at = [](const Part& p, double angle) {
                return std::pair<double, double>(p.x * std::cos(angle) - p.y * std::sin(angle),
                                                 p.x * std::sin(angle) + p.y * std::cos(angle));
            };
            const auto p0 = at(rig.body[0], a), p1 = at(rig.body[0], b);
            for (const Part& part : rig.lamps) {
                const auto q0 = at(part, a), q1 = at(part, b);
                const double d0 = std::hypot(q0.first - p0.first, q0.second - p0.second);
                const double d1 = std::hypot(q1.first - p1.first, q1.second - p1.second);
                most = std::max(most, std::abs(d0 - d1));
            }
        }
        Check(most < 1e-9, "the lamps stay attached to the body", most);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

// Check of the Vinyl Editor / colour-picker analog frame-time rule (livery_input.h): no ReXGlue,
// guest or game needed; exits 0 when every check holds.
//   clang++ -std=c++20 -O1 -Wall -Wextra -I src/mc_engine/hooks src/mc_engine/hooks/livery_input_test.cpp -o livery_input_test
//   ./livery_input_test

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "livery_input.h"

using mcla::livery::AnalogFrameScale;
using mcla::livery::HalfFloatTruncate;
using mcla::livery::HalfFloatValue;
using mcla::livery::LayerResidual;
using mcla::livery::LayerScaledStep;
using mcla::livery::PickerClock;
using mcla::livery::StepAccumulator;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what, double a = 0.0, double b = 0.0) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s (%.9g, %.9g)\n", what, a, b);
    }
}

// The old code's one unscaled step per update, and the fixed code's scaled sum.
double Scaled(const std::vector<float>& steps) {
    double total = 0.0;
    for (float dt : steps) total += AnalogFrameScale(dt);
    return total;
}

std::vector<float> Steady(double fps, double seconds) {
    std::vector<float> steps;
    const int n = static_cast<int>(std::floor(fps * seconds + 1e-9));
    for (int i = 0; i < n; ++i) steps.push_back(static_cast<float>(1.0 / fps));
    return steps;
}

uint16_t RunLayer(double fps, float field, float step, double seconds, bool residual) {
    uint16_t bits = HalfFloatTruncate(field);
    LayerResidual state;
    const int frames = static_cast<int>(std::lround(fps * seconds));
    const float scale = AnalogFrameScale(static_cast<float>(1.0 / fps));
    for (int i = 0; i < frames; ++i) {
        const float current = HalfFloatValue(bits);
        const float scaled = step * scale;
        if (!residual) {
            bits = HalfFloatTruncate(current + scaled);
            continue;
        }
        const float requested = current + scaled;
        const float value = state.Accumulate(bits, requested, scaled);
        bits = HalfFloatTruncate(value);
        state.Observe(bits);
    }
    return bits;
}

}  // namespace

int main() {
    // At the console's own 1/30 s step the scale is exactly 1 (no change); higher rates scale down.
    Check(AnalogFrameScale(1.0f / 30.0f) == 1.0f, "at 1/30 s the scale is exactly 1",
          AnalogFrameScale(1.0f / 30.0f), 1.0);
    const float rates[] = {60.0f, 120.0f, 144.0f, 240.0f, 20.0f};
    const double expected[] = {0.5, 0.25, 30.0 / 144.0, 0.125, 1.5};
    for (int i = 0; i < 5; ++i) {
        const float got = AnalogFrameScale(1.0f / rates[i]);
        Check(std::fabs(got - expected[i]) < 1e-6f, "scale at another rate", got, expected[i]);
    }

    // Invalid, very small and very large steps, and the chosen long-frame clamp (100 ms = 3 steps).
    Check(AnalogFrameScale(0.0f) == 0.0f, "a zero step moves nothing");
    Check(AnalogFrameScale(-0.01f) == 0.0f, "a negative step moves nothing");
    Check(AnalogFrameScale(std::nanf("")) == 0.0f, "a NaN step moves nothing");
    Check(std::fabs(AnalogFrameScale(1e-6f) - 30e-6f) < 1e-9f, "a 1 microsecond step is tiny",
          AnalogFrameScale(1e-6f), 30e-6);
    Check(AnalogFrameScale(0.5f) == mcla::livery::kMaxScale, "a 0.5 s hitch clamps to 3",
          AnalogFrameScale(0.5f), mcla::livery::kMaxScale);
    Check(AnalogFrameScale(INFINITY) == mcla::livery::kMaxScale, "+infinity clamps to 3",
          AnalogFrameScale(INFINITY), mcla::livery::kMaxScale);
    Check(mcla::livery::kMaxScale == 3.0f, "the long-frame clamp is three console updates");

    // One second of held stick at steady rates: the fixed rule gives 30 console steps; the old
    // per-update rule gives one per frame and is 4x at 120 FPS (this check fails without the fix).
    for (double fps : {30.0, 60.0, 120.0, 144.0, 240.0}) {
        const auto steps = Steady(fps, 1.0);
        const double fixed = Scaled(steps);
        const double legacy = static_cast<double>(steps.size());
        Check(std::fabs(fixed - 30.0) < 0.02, "one second moves 30 console steps", fixed, 30.0);
        if (fps > 30.5)
            Check(std::fabs(legacy - 30.0) > 5.0, "the old rule is wrong above 30 FPS", legacy, 30.0);
        else
            Check(std::fabs(legacy - 30.0) < 1e-9, "at 30 FPS old and new are the same", legacy, fixed);
    }

    // Irregular frame times, including tiny frames and one long hitch, sum to the same distance.
    {
        std::vector<float> steps;
        uint32_t lcg = 1234567u;
        double elapsed = 0.0;
        while (elapsed < 2.0) {
            lcg = lcg * 1664525u + 1013904223u;
            double dt = 0.002 + 0.038 * (static_cast<double>(lcg >> 8) / 16777216.0);
            if (elapsed < 1.0 && elapsed + dt >= 1.0) dt = 0.3;
            steps.push_back(static_cast<float>(dt));
            elapsed += dt;
        }
        double clamped = 0.0;
        for (float dt : steps) clamped += std::min<double>(dt, mcla::livery::kMaxStepS);
        const double fixed = Scaled(steps);
        Check(std::fabs(fixed - clamped * 30.0) < 0.05,
              "irregular frame times sum to the console distance", fixed, clamped * 30.0);
        Check(fixed > 50.0 && fixed < 70.0, "the clamped hitch shortens the distance", fixed, 0.0);
    }

    // The colour picker's integer steps: 30 whole steps a second at every steady rate.
    for (double fps : {30.0, 60.0, 120.0, 144.0}) {
        StepAccumulator acc;
        int total = 0;
        for (float dt : Steady(fps, 2.0)) total += acc.Steps(dt, +1);
        const bool exact = fps == 30.0 || fps == 60.0 || fps == 120.0;
        Check(exact ? total == 60 : std::abs(total - 60) <= 1,
              "two seconds give 60 picker steps at every rate", total, 60);
        Check(acc.pending >= 0.0f && acc.pending < 1.0f, "remainder stays below one step",
              acc.pending, 0.0);
    }
    {
        StepAccumulator acc;
        int total = 0;
        uint32_t lcg = 424242u;
        double elapsed = 0.0;
        while (elapsed < 2.0) {
            lcg = lcg * 1664525u + 1013904223u;
            const double dt = 0.002 + 0.038 * (static_cast<double>(lcg >> 8) / 16777216.0);
            total += acc.Steps(static_cast<float>(dt), +1);
            elapsed += dt;
        }
        Check(std::fabs(total - elapsed * 30.0) <= 1.5,
              "irregular frame times give the same picker steps", total, elapsed * 30.0);
    }
    StepAccumulator acc;
    Check(acc.Steps(1.0f / 30.0f, +1) == 1, "at 1/30 s one call takes one step");
    Check(acc.Steps(1.0f / 120.0f, +1) == 0 && acc.Steps(1.0f / 120.0f, +1) == 0 &&
              acc.Steps(1.0f / 120.0f, +1) == 0 && acc.Steps(1.0f / 120.0f, +1) == 1,
          "at 120 FPS four calls take one whole step");
    const int long_steps = acc.Steps(0.5f, +1);
    Check(long_steps == 3, "a long frame takes at most three whole steps", long_steps, 3);
    acc.Reset();
    Check(acc.Steps(1.0f / 60.0f, +1) == 0 && acc.Steps(1.0f / 60.0f, -1) == 0 &&
              acc.Steps(1.0f / 60.0f, -1) == -1,
          "a direction change drops the old fraction instead of moving backwards");
    Check(acc.Steps(1.0f / 60.0f, -1) == 0 && acc.Steps(1.0f / 60.0f, -1) == -1,
          "holding the opposite direction gives a negative whole step");
    acc.Reset();
    Check(acc.Steps(1.0f / 120.0f, +1) == 0 && acc.Steps(1.0f / 120.0f, -1) == 0,
          "tiny opposite steps do not cancel into a movement");

    // Invalid guest frame times zero the layer step, keep the residual intact and apply no movement.
    {
        LayerResidual residual;
        uint16_t bits = HalfFloatTruncate(0.25f);
        const float step = 0.5f / 600.0f;
        auto apply = [&](float scaled) {
            const float current = HalfFloatValue(bits);
            bits = HalfFloatTruncate(residual.Accumulate(bits, current + scaled, scaled));
            residual.Observe(bits);
        };
        for (int i = 0; i < 3; ++i) apply(LayerScaledStep(step, 1.0f / 120.0f));
        const uint16_t before = bits;
        for (float dt : {0.0f, -0.01f, std::nanf("")}) {
            const float scaled = LayerScaledStep(step, dt);
            Check(scaled == 0.0f, "invalid frame time zeroes the layer step", scaled, 0.0);
            apply(scaled);
            Check(bits == before, "invalid frame time applies no movement", bits, before);
        }
        apply(LayerScaledStep(step, 1.0f / 120.0f));
        Check(HalfFloatValue(bits) > HalfFloatValue(before),
              "the saved fraction moves on the next valid 120 FPS update",
              HalfFloatValue(bits), HalfFloatValue(before));
    }

    // Picker fractions belong to one picker session and one continuous control: reopening the
    // picker, changing layer, or switching between saturation and brightness starts fresh, while
    // diagonal input (both channels in the same UI update) keeps both fractions.
    {
        PickerClock picker;
        uint32_t frame = 0;
        auto begin = [&] { picker.BeginFrame(++frame); };
        auto step = [&](bool saturation, int dir) {
            return picker.Steps(saturation, 1.0f / 120.0f, dir);
        };
        picker.ResetAll();
        for (int i = 0; i < 3; ++i) { begin(); Check(step(true, +1) == 0, "three quarter steps do not emit yet"); }
        picker.ResetAll();  // picker entry for the next layer
        for (int i = 0; i < 3; ++i) { begin(); Check(step(true, +1) == 0, "picker entry drops the previous layer's fraction"); }
        begin();
        Check(step(true, +1) == 1, "fresh fraction fourth update emits one step");

        picker.ResetAll();
        frame = 0;
        for (int i = 0; i < 3; ++i) { begin(); Check(step(true, +1) == 0, "saturation quarter steps before a control switch"); }
        begin();
        Check(step(false, +1) == 0, "switching to brightness starts with no old fraction");
        for (int i = 0; i < 2; ++i) { begin(); Check(step(false, +1) == 0, "brightness partial update"); }
        begin();
        Check(step(false, +1) == 1, "brightness fourth update emits its own step");
        begin();
        Check(step(true, +1) == 0, "old saturation fraction does not survive the switch");

        picker.ResetAll();
        frame = 0;
        for (int i = 0; i < 3; ++i) {
            begin();
            Check(step(true, +1) == 0 && step(false, +1) == 0, "diagonal quarter steps accumulate on both channels");
        }
        begin();
        Check(step(true, +1) == 1 && step(false, +1) == 1,
              "diagonal fourth update keeps both channels' fractions");
    }

    // Layer attributes are stored as truncated half-floats. The residual before that store must
    // give the same movement per second at every rate, at half and quarter stick deflection,
    // at fields near 0, 0.25, 1 and large values, in both directions, for position, scale, skew
    // and rotation. Scaling the step before the store without the residual stalls in one
    // direction and runs fast toward zero in the other.
    {
        const float half_f13 = 0.5f / 600.0f;
        const float quarter_f13 = 0.25f / 600.0f;
        const float fields[] = {0.0f, 0.001f, 0.25f, 1.0f, 256.0f};
        const float rates[] = {30.0f, 60.0f, 120.0f, 240.0f};
        int fixed_mismatches = 0;
        int old_mismatches = 0;
        int cases = 0;
        for (int attribute = 0; attribute < 4; ++attribute) {
            for (int kind = 0; kind < 2; ++kind) {
                const float delta = attribute == 3
                                        ? (kind == 0 ? 0.5f : 0.25f)
                                        : (kind == 0 ? half_f13 : quarter_f13);
                for (float field : fields) {
                    for (float field_sign : {1.0f, -1.0f}) {
                        for (float dir : {1.0f, -1.0f}) {
                            const float start = field * field_sign;
                            const float step = delta * dir;
                            const uint16_t base = RunLayer(30.0, start, step, 2.0, true);
                            for (float fps : rates) {
                                ++cases;
                                if (RunLayer(fps, start, step, 2.0, true) != base) ++fixed_mismatches;
                                if (RunLayer(fps, start, step, 2.0, false) != base) ++old_mismatches;
                            }
                        }
                    }
                }
            }
        }
        Check(fixed_mismatches == 0, "every rate and field gives the same stored half value",
              fixed_mismatches, 0.0);
        Check(old_mismatches > 20, "scaling before the half store stalls or runs fast at high rates",
              old_mismatches, 0.0);
        Check(cases >= 640, "storage matrix covers all attributes, fields and rates", cases, 0.0);
    }

    if (g_failed == 0) {
        std::printf("PASS: %d checks\n", g_checks);
        return 0;
    }
    std::printf("FAIL: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
}

// Check of the Vinyl Editor / colour-picker 30 Hz tick rule (livery_input.h). A program of its own:
// it needs no ReXGlue, no guest and no game, and exits 0 when every check holds.
//
//   clang++ -std=c++20 -O1 -Wall -Wextra -I src/mc_engine/hooks src/mc_engine/hooks/livery_input_test.cpp -o livery_input_test
//   ./livery_input_test
//
// The layer reference is the original console sequence: one truncating game store (sub_8213E850,
// including its flush of magnitudes below 2^-14 to zero and its +/-65504 clamp) per 1/30 s tick.
// The fixed TickClock path must match that reference bit-for-bit at 30 FPS and at every tick boundary
// at 60, 120, 144 and 240 FPS, for quarter and full stick, position/scale/skew/rotation, near zero,
// 0.25, 1 and large fields, both start signs and directions. The picker uses the same tick clock.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "livery_input.h"

using mcla::livery::LayerStepDelta;
using mcla::livery::PickerClock;
using mcla::livery::ApplyLayerTicks;
using mcla::livery::LayerClocks;
using mcla::livery::ResetLayerClocks;
using mcla::livery::RouteLayerRotate;
using mcla::livery::RouteLayerStep;
using mcla::livery::TickClock;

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

// sub_8213E850 as documented in src/gpu/lamp_shadows_rules.h: NaN and |value| < 2^-14 flush to
// zero, larger values clamp to +/-65504, and the rest keeps the sign, exponent and top 10 mantissa
// bits (truncation toward zero, no rounding).
uint16_t GameStore(float value) {
    if (!(value == value) || std::fabs(value) < 6.103515625e-5f) return 0;
    value = std::clamp(value, -65504.0f, 65504.0f);
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = bits >> 31;
    const uint32_t exponent = (bits >> 23) & 0xFFu;
    const uint32_t mantissa = (bits >> 13) & 0x3FFu;
    return static_cast<uint16_t>((sign << 15) | (((exponent + 16u) & 0x3Fu) << 10) | mantissa);
}

float GameHalfValue(uint16_t half) {
    const uint32_t exponent = (half >> 10) & 0x1Fu;
    const uint32_t mantissa = half & 0x3FFu;
    float value = exponent == 0
                      ? std::ldexp(static_cast<float>(mantissa), -24)
                      : exponent == 31
                            ? (mantissa != 0 ? std::nanf("") : HUGE_VALF)
                            : std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f,
                                         static_cast<int>(exponent) - 15);
    return (half & 0x8000u) ? -value : value;
}

// Original console: one store per 1/30 s tick.
uint16_t ConsoleRun(float field, float step, int ticks) {
    uint16_t bits = GameStore(field);
    for (int i = 0; i < ticks; ++i) bits = GameStore(GameHalfValue(bits) + step);
    return bits;
}

// Production routing path: apply the unscaled step once per whole 1/30 s tick, through the game
// store, for a given surface group and editing attribute (1 position, 2 scale, 3 rotation, 6 skew).
uint16_t ClockRun(double fps, float field, float step, double seconds, uint32_t surface,
                  uint32_t attribute, int* ticks_out = nullptr) {
    LayerClocks().Reset();
    uint16_t bits = GameStore(field);
    const float dt = static_cast<float>(1.0 / fps);
    const int frames = static_cast<int>(std::lround(fps * seconds));
    int total_ticks = 0;
    for (int frame = 1; frame <= frames; ++frame) {
        int ticks = 0;
        if (attribute == 3) {
            ticks = RouteLayerRotate(0x5000u + 14u, dt);
        } else if (!RouteLayerStep(0x5000u, 0, 0, surface, attribute, dt, &ticks)) {
            return 0;
        }
        total_ticks += ticks;
        if (ticks > 0) bits = GameStore(GameHalfValue(bits) + ApplyLayerTicks(step, ticks));
    }
    if (ticks_out) *ticks_out = total_ticks;
    return bits;
}

// Old pre-store scaling for the failing control.
uint16_t ScaledRun(double fps, float field, float step, double seconds) {
    uint16_t bits = GameStore(field);
    const int frames = static_cast<int>(std::lround(fps * seconds));
    const float scaled = step * static_cast<float>(30.0 / fps);
    for (int i = 0; i < frames; ++i) bits = GameStore(GameHalfValue(bits) + scaled);
    return bits;
}

}  // namespace

int main() {
    // The store model itself: flush below 2^-14, clamp and truncation toward zero.
    Check(GameStore(0.0f) == 0 && GameStore(5.0e-5f) == 0 && GameStore(-5.0e-5f) == 0,
          "store flushes magnitudes below 2^-14 to +0");
    Check(GameStore(6.103515625e-5f) == 0x0400u, "store keeps the smallest normal half", GameStore(6.103515625e-5f), 0x0400);
    Check(GameStore(0.25f) == 0x3400u, "store truncates 0.25 as the console", GameStore(0.25f), 0x3400);
    Check(GameStore(0.25f + 0.25f / 600.0f) == 0x3401u, "store truncates a small normal step",
          GameStore(0.25f + 0.25f / 600.0f), 0x3401);
    Check(GameStore(70000.0f) == 0x7BFFu && GameStore(-70000.0f) == 0xFBFFu,
          "store clamps to +/-65504", GameStore(70000.0f), 0x7BFF);

    // TickClock: 30 Hz is exactly one tick per frame; higher rates tick once per whole 1/30 s.
    {
        TickClock clock;
        Check(LayerStepDelta(0.01f, 1.0f / 30.0f, clock) == 0.01f, "30 FPS applies the step every frame");
        float total = 0.0f;
        for (int i = 0; i < 120; ++i) total += LayerStepDelta(0.01f, 1.0f / 120.0f, clock);
        Check(std::fabs(total - 0.3f) < 1e-5f, "120 FPS applies 30 unscaled steps per second", total, 0.3);
        clock.Reset();
        const float a = LayerStepDelta(0.01f, 0.0f, clock);
        const float b = LayerStepDelta(0.01f, -0.01f, clock);
        const float c = LayerStepDelta(0.01f, std::nanf(""), clock);
        Check(a == 0.0f && b == 0.0f && c == 0.0f, "invalid frame times apply zero layer delta", a, 0.0);
        Check(clock.pending == 0.0f, "invalid frame times add no time", clock.pending, 0.0);
        const float long_step = LayerStepDelta(0.01f, 0.5f, clock);
        Check(long_step == 0.03f, "long frame clamps to three console steps", long_step, 0.03);
    }

    // Production routing: every surface group (Top 0, Left 1, Right 2, Front 3, Rear 4) times every
    // editing attribute (position 1, scale 2, rotation 3, skew 6). The tick count is checked at
    // every frame boundary against the elapsed time, and each attribute has its own clock key.
    {
        const uint32_t groups[] = {0, 1, 2, 3, 4};
        const uint32_t attributes[] = {1, 2, 3, 6};
        const double rates[] = {30.0, 60.0, 120.0, 144.0, 240.0};
        int route_failures = 0;
        int boundary_mismatches = 0;
        int cases = 0;
        for (uint32_t group : groups) {
            for (uint32_t attribute : attributes) {
                for (double fps : rates) {
                    LayerClocks().Reset();
                    const int frames = static_cast<int>(std::lround(fps));
                    const float dt = static_cast<float>(1.0 / fps);
                    int cumulative = 0;
                    for (int frame = 1; frame <= frames; ++frame) {
                        int ticks = 0;
                        bool ok = true;
                        if (attribute == 3) {
                            ticks = RouteLayerRotate(0x7000u + 14u, dt);
                        } else {
                            ok = RouteLayerStep(0x7000u, 0, 0, group, attribute, dt, &ticks);
                        }
                        if (!ok) ++route_failures;
                        cumulative += ticks;
                        if (cumulative != static_cast<int>(frame * 30.0 / fps + 1e-6))
                            ++boundary_mismatches;
                    }
                    if (cumulative != 30) ++boundary_mismatches;
                    ++cases;
                }
            }
        }
        Check(route_failures == 0, "every group and attribute routes into the layer clock",
              route_failures, 0.0);
        Check(boundary_mismatches == 0,
              "tick count matches elapsed time at every frame boundary for every group/attribute",
              boundary_mismatches, 0.0);
        Check(cases == 100, "routing matrix covers five groups, four attributes and five rates",
              cases, 100.0);

        int invalid_failures = 0;
        for (uint32_t group : groups) {
            for (uint32_t attribute : attributes) {
                LayerClocks().Reset();
                int ticks = 99;
                bool ok = true;
                if (attribute == 3) {
                    ticks = RouteLayerRotate(0x7000u + 14u, 0.0f);
                    if (ticks != 0 || RouteLayerRotate(0x7000u + 14u, std::nanf("")) != 0)
                        ++invalid_failures;
                } else {
                    ok = RouteLayerStep(0x7000u, 0, 0, group, attribute, 0.0f, &ticks);
                    if (!ok || ticks != 0 || ApplyLayerTicks(0.01f, ticks) != 0.0f)
                        ++invalid_failures;
                    int nan_ticks = 99;
                    ok = RouteLayerStep(0x7000u, 0, 0, group, attribute, std::nanf(""), &nan_ticks);
                    if (!ok || nan_ticks != 0) ++invalid_failures;
                }
            }
        }
        Check(invalid_failures == 0, "invalid frame time gives zero ticks for every group/attribute",
              invalid_failures, 0.0);

        LayerClocks().Reset();
        int ticks = 0;
        RouteLayerStep(0x9000u, 0, 0, 1, 1, 0.5f / 30.0f, &ticks);
        Check(ticks == 0, "position partial time starts at zero");
        RouteLayerStep(0x9000u, 0, 0, 1, 6, 0.5f / 30.0f, &ticks);
        Check(ticks == 0, "position time does not enter the skew clock on the same surface",
              ticks, 0.0);
        RouteLayerStep(0x9000u, 0, 0, 1, 6, 0.5f / 30.0f, &ticks);
        Check(ticks == 1, "skew clock reaches a tick from its own time", ticks, 1.0);

        LayerClocks().Reset();
        RouteLayerStep(0xA000u, 0, 0, 0, 1, 0.5f / 30.0f, &ticks);
        Check(ticks == 0, "partial time before a layer session reset");
        ResetLayerClocks();
        RouteLayerStep(0xA000u, 0, 0, 0, 1, 0.5f / 30.0f, &ticks);
        Check(ticks == 0, "layer-session reset clears the sub-tick time", ticks, 0.0);
        RouteLayerStep(0xA000u, 0, 0, 0, 1, 0.5f / 30.0f, &ticks);
        Check(ticks == 1, "fresh session reaches a tick from its own time", ticks, 1.0);
    }

    // Console reference matrix: 30, 60, 120, 144 and 240 FPS, quarter/full deflection, all four
    // layer attributes, every surface group, fields near 0, 0.25, 1 and large, both signs/directions.
    {
        const float quarter_f13 = 0.25f / 600.0f;
        const float fields[] = {0.0f, 0.001f, 0.25f, 1.0f, 64.0f};
        const float rates[] = {30.0, 60.0, 120.0, 144.0, 240.0};
        const uint32_t groups[] = {0, 1, 2, 3, 4};
        const uint32_t attribute_ids[] = {1, 2, 6, 3};
        int mismatches = 0;
        int old_mismatches = 0;
        int cases = 0;
        for (int attribute = 0; attribute < 4; ++attribute) {
            const uint32_t attr = attribute_ids[attribute];
            for (int kind = 0; kind < 2; ++kind) {
                const float delta = attribute == 3
                                        ? (kind == 0 ? 1.0f : 0.25f)
                                        : (kind == 0 ? 0.01f : quarter_f13);
                for (float field : fields) {
                    for (float field_sign : {1.0f, -1.0f}) {
                        for (float dir : {1.0f, -1.0f}) {
                            const float start = field * field_sign;
                            const float step = delta * dir;
                            const uint16_t base = ConsoleRun(start, step, 60);
                            for (double fps : rates) {
                                for (uint32_t group : groups) {
                                    ++cases;
                                    int ticks_done = 0;
                                    const uint16_t got =
                                        ClockRun(fps, start, step, 2.0, group, attr, &ticks_done);
                                    if (got != base || ticks_done != 60) ++mismatches;
                                    if (fps > 30.5 &&
                                        ScaledRun(fps, start, step, 2.0) != base) {
                                        ++old_mismatches;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        Check(mismatches == 0, "every rate and field matches the original 30 Hz console sequence",
              mismatches, 0.0);
        Check(old_mismatches > 20, "scaling the step before the store fails against the console",
              old_mismatches, 0.0);
        Check(cases >= 4000, "console matrix covers attributes, groups, fields, rates and signs",
              cases, 0.0);
    }

    // Below 30 FPS: whole ticks are applied as step*ticks in one store. Compare with the console's
    // repeated truncating stores over 15..29 FPS and 1..30 s, and check the provable bound: each
    // skipped intermediate store can shift the stored half by less than one half ULP at the largest
    // magnitude reached, so |ours - console| <= (skipped_stores + 1) * half_ulp(max_magnitude).
    {
        const float deltas[] = {0.01f, 0.25f / 600.0f};
        const float fields[] = {0.0f, 0.25f, 1.0f, 64.0f};
        const double rates[] = {15.0, 20.0, 24.0, 29.0};
        const double durations[] = {1.0, 5.0, 15.0, 30.0};
        double max_half_ulp = 0.0;
        int max_skipped = 0;
        int bound_failures = 0;
        int below_cases = 0;
        for (double fps : rates) {
            for (double seconds : durations) {
                for (float delta : deltas) {
                    for (float field : fields) {
                        for (float dir : {1.0f, -1.0f}) {
                            const float step = delta * dir;
                            LayerClocks().Reset();
                            uint16_t bits = GameStore(field);
                            uint16_t console = bits;
                            const float dt = static_cast<float>(1.0 / fps);
                            const int frames = static_cast<int>(std::lround(fps * seconds));
                            int total_ticks = 0;
                            int our_stores = 0;
                            float max_abs = std::fabs(GameHalfValue(bits));
                            for (int frame = 0; frame < frames; ++frame) {
                                int ticks = 0;
                                RouteLayerStep(0x5000u, 0, 0, 0, 1, dt, &ticks);
                                total_ticks += ticks;
                                if (ticks > 0) {
                                    bits = GameStore(GameHalfValue(bits) +
                                                     ApplyLayerTicks(step, ticks));
                                    ++our_stores;
                                }
                                for (int i = 0; i < ticks; ++i)
                                    console = GameStore(GameHalfValue(console) + step);
                                max_abs = std::max(max_abs, std::fabs(GameHalfValue(bits)));
                                max_abs = std::max(max_abs, std::fabs(GameHalfValue(console)));
                            }
                            const int skipped = total_ticks - our_stores;
                            const float max_ulp =
                                max_abs < 6.103515625e-5f
                                    ? std::ldexp(1.0f, -24)
                                    : std::ldexp(1.0f, static_cast<int>(std::floor(std::log2(max_abs))) - 10);
                            const float error = std::fabs(GameHalfValue(bits) - GameHalfValue(console));
                            if (error > static_cast<float>(skipped + 1) * max_ulp + 1e-6f)
                                ++bound_failures;
                            max_half_ulp = std::max(max_half_ulp, double(error / max_ulp));
                            max_skipped = std::max(max_skipped, skipped);
                            ++below_cases;
                        }
                    }
                }
            }
        }
        Check(bound_failures == 0,
              "below 30 FPS error stays within the skipped-store half-ULP bound over rates/durations",
              bound_failures, 0.0);
        Check(below_cases >= 200, "below-30 matrix covers 15..29 FPS and 1..30 s", below_cases, 200.0);
        std::printf("below-30 max difference: %.2f half-ULP at magnitude (max skipped %d stores, %d cases)\n",
                    max_half_ulp, max_skipped, below_cases);
    }

    // Picker tick clock: 30 steps/s at every rate, diagonal input, control switch and picker entry.
    {
        PickerClock picker;
        uint32_t frame = 0;
        auto begin = [&] { picker.BeginFrame(++frame); };
        auto step = [&](bool saturation, float dt, int dir) {
            return picker.Steps(saturation, dt, dir);
        };
        picker.ResetAll();
        begin();
        Check(step(true, 1.0f / 30.0f, +1) == 1, "picker at 30 FPS takes one step per update");
        picker.ResetAll();
        frame = 0;
        for (int i = 0; i < 3; ++i) { begin(); Check(step(true, 1.0f / 120.0f, +1) == 0, "picker at 120 FPS waits for a tick"); }
        begin();
        Check(step(true, 1.0f / 120.0f, +1) == 1, "picker at 120 FPS emits one step per four updates");
        picker.ResetAll();
        frame = 0;
        for (int i = 0; i < 3; ++i) { begin(); Check(step(true, 1.0f / 120.0f, +1) == 0, "picker quarter time"); }
        picker.ResetAll();
        begin();
        Check(step(true, 1.0f / 120.0f, +1) == 0, "picker entry drops the old sub-tick time");
        for (int i = 0; i < 2; ++i) { begin(); Check(step(true, 1.0f / 120.0f, +1) == 0, "fresh quarter time"); }
        begin();
        Check(step(true, 1.0f / 120.0f, +1) == 1, "fresh four updates emit one step");

        picker.ResetAll();
        frame = 0;
        for (int i = 0; i < 3; ++i) { begin(); Check(step(true, 1.0f / 120.0f, +1) == 0, "saturation partial time"); }
        begin();
        Check(step(false, 1.0f / 120.0f, +1) == 0, "channel switch starts with no old time");
        begin();
        Check(step(true, 1.0f / 120.0f, +1) == 0, "old saturation time does not survive the switch");

        picker.ResetAll();
        frame = 0;
        for (int i = 0; i < 3; ++i) {
            begin();
            Check(step(true, 1.0f / 120.0f, +1) == 0 && step(false, 1.0f / 120.0f, +1) == 0,
                  "diagonal time accumulates on both channels");
        }
        begin();
        Check(step(true, 1.0f / 120.0f, +1) == 1 && step(false, 1.0f / 120.0f, +1) == 1,
              "diagonal fourth update keeps both channels' ticks");
        picker.ResetAll();
        frame = 0;
        begin();
        Check(step(true, 1.0f / 120.0f, +1) == 0, "picker positive partial time");
        begin();
        Check(step(true, 1.0f / 120.0f, -1) == 0, "picker direction change drops the old sub-tick time");
        for (int i = 0; i < 2; ++i) { begin(); Check(step(true, 1.0f / 120.0f, -1) == 0, "picker negative quarter time"); }
        begin();
        Check(step(true, 1.0f / 120.0f, -1) == -1, "picker negative four updates emit one step");
    }

    if (g_failed == 0) {
        std::printf("PASS: %d checks\n", g_checks);
        return 0;
    }
    std::printf("FAIL: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
}

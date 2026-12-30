// Keeps traffic cars' drawn body lean steady at high frame rates (traffic_lean_core.h has the cause and the rule).
//
// The game's model update (0x82794FA8: r3 the item's model block, r4 the car, f1 the update's length, r6 the camera) reads
// the car's speed change at car + 224 and rolls and pitches the car's bone matrices by it. The velocity is written by the
// vehicle update (0x826FA510) from single-precision positions and the update length it was given, which that update saves
// at car + 460, and the speed change is the difference of two such velocities. The model update is where the change
// becomes the drawn pose. This hook gives the model update a smoothed change for the length of the call and puts the
// game's own value back after it: the simulation, the collisions and the AI keep the bytes they wrote. The car, the body,
// the wheels, the lamps, the soft shadow and the reflections all read the result of this one update, so they stay
// together.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <unordered_map>

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "settings/larecomp_settings.h"
#include "traffic_lean_core.h"

REX_EXTERN(__imp__rex_sub_82794FA8);

namespace {

constexpr uint32_t kCarAccel = 224;
constexpr uint32_t kCarVelocity = 208;
constexpr uint32_t kCarMovedStep = 460;
constexpr uint32_t kCarFlags = 500;
constexpr uint32_t kGameClock = 0x827D7500;
constexpr uint32_t kClockStep = 8, kClockStepUnscaled = 0x58;
constexpr uint8_t kAmbientFlag = 0x40;
constexpr uint8_t kNotTrafficFlags = 0x20 | 0x80;

bool Plausible(uint32_t p) { return p >= 0x10000u && p < 0xE0000000u; }

std::mutex g_lock;
std::unordered_map<uint32_t, larecomp::traffic_lean::Filter> g_filters;

}  // namespace

extern "C" REX_FUNC(rex_sub_82794FA8) {
    const bool fix = larecomp::settings::mcla_traffic_lean_fix.Get();
    if (!fix) {
        if (!g_filters.empty()) {
            std::lock_guard<std::mutex> guard(g_lock);
            g_filters.clear();
        }
        __imp__rex_sub_82794FA8(ctx, base);
        return;
    }
    const uint32_t car = ctx.r4.u32;
    if (!Plausible(car) || base[car + kCarFlags] & kNotTrafficFlags || !(base[car + kCarFlags] & kAmbientFlag)) {
        __imp__rex_sub_82794FA8(ctx, base);
        return;
    }
    float raw[3], velocity[3], out[3];
    for (uint32_t i = 0; i < 3; ++i) raw[i] = ReadGuestF32(base, car + kCarAccel + 4 * i);
    for (uint32_t i = 0; i < 3; ++i) velocity[i] = ReadGuestF32(base, car + kCarVelocity + 4 * i);
    const double scaled = ReadGuestF32(base, kGameClock + kClockStep);
    const double unscaled = ReadGuestF32(base, kGameClock + kClockStepUnscaled);
    const double moved = ReadGuestF32(base, car + kCarMovedStep);
    const double reference = scaled > 0.0 && unscaled > 0.0 ? larecomp::traffic_lean::kReferenceStep * (scaled / unscaled) : 0.0;
    bool changed = false;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        changed = g_filters[car].Apply(scaled, moved, reference, velocity, out);
        if (g_filters.size() > 2048) g_filters.clear();
    }
    if (!changed) {
        __imp__rex_sub_82794FA8(ctx, base);
        return;
    }
    for (uint32_t i = 0; i < 3; ++i) WriteGuestF32(base, car + kCarAccel + 4 * i, out[i]);
    __imp__rex_sub_82794FA8(ctx, base);
    for (uint32_t i = 0; i < 3; ++i) WriteGuestF32(base, car + kCarAccel + 4 * i, raw[i]);
}

#else  // REXGLUE_HAS_XEO3_TARGET

namespace mc::traffic_lean {
void Unused() {}
}  // namespace mc::traffic_lean

#endif

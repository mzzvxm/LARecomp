#pragma once
//
// Sanitizes non-finite window/glass tint values right before the game uploads
// TintColors and BumpedTintColors in sub_82357DC0 (hooks/window_tint_limit.cpp).
// Pure: no ReXGlue, no guest memory; window_tint_limit_test.cpp checks it alone.
//
// Every finite RGBA tint value (including values outside the garage's range,
// such as negative or large RGB channels that produce chrome/mirror glass or
// tinted lamp covers, and negative or >1 alpha values) passes through bit for
// bit so every car keeps its 1.0.11 appearance.
//
// Only non-finite values (NaN, +Inf, -Inf) are replaced, each mapped to a
// finite value well inside RGBA16F range that draws the same result as 1.0.11
// without letting NaN/Inf enter the host render target:
// - Non-finite RGB -> -1024.0f (drives xCarGlass and xbumpedglass output <= 0,
//   clamping to pitch black as NaN/+Inf/-Inf did in 1.0.11).
// - Non-finite alpha -> -1.0f (drives saturate(fresnel + alpha) to 0.0,
//   drawing clear glass as NaN/+Inf/-Inf alpha did in 1.0.11).
// CarConfig and saves are never modified.

#include <cmath>
#include <cstdint>
#include <cstring>

#include "neon_limit.h"

namespace mcla::window_tint_limit {

inline constexpr uint32_t kTintSlotCount = 9;
inline constexpr uint32_t kTintStride = 16;

// Finite replacements matching 1.0.11 visuals while staying well inside FP16.
inline constexpr float kNonFiniteRgbFallback = -1024.0f;
inline constexpr float kNonFiniteAlphaFallback = -1.0f;

// Sanitizes one RGBA tint entry. Returns false and copies exact bits when all
// four channels are finite (including negative and large values outside the
// garage's range). Replaces only non-finite channels.
inline bool LimitTintRgba(const float in[4], float out[4]) {
    bool changed = false;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(in[i])) {
            out[i] = kNonFiniteRgbFallback;
            changed = true;
        } else {
            std::memcpy(&out[i], &in[i], sizeof(float));
        }
    }
    if (!std::isfinite(in[3])) {
        out[3] = kNonFiniteAlphaFallback;
        changed = true;
    } else {
        std::memcpy(&out[3], &in[3], sizeof(float));
    }
    return changed;
}

// Sanitizes a guest array of `count` vec4 tint entries in place, writing back
// only entries that changed.
template <class Mem>
inline void ApplyTintArrayLimit(Mem& mem, uint32_t addr, uint32_t count = kTintSlotCount) {
    if (!mcla::neon_limit::PlausiblePtr(addr)) return;
    for (uint32_t slot = 0; slot < count; ++slot) {
        const uint32_t base = addr + slot * kTintStride;
        const float in[4] = {
            mem.F32(base),
            mem.F32(base + 4u),
            mem.F32(base + 8u),
            mem.F32(base + 12u),
        };
        float out[4];
        if (!LimitTintRgba(in, out)) continue;
        for (uint32_t k = 0; k < 4u; ++k) {
            mem.WriteF32(base + 4u * k, out[k]);
        }
    }
}

}  // namespace mcla::window_tint_limit

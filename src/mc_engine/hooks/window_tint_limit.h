#pragma once
//
// Limits non-finite and out-of-range window/glass tint values right before the
// game uploads TintColors and BumpedTintColors in sub_82357DC0 (hooks/window_tint_limit.cpp).
// Pure: no ReXGlue, no guest memory; window_tint_limit_test.cpp checks it alone.
//
// All stock and garage window, headlight and taillight tints lie within [0.0, 1.0]
// in every channel and stay bit-for-bit identical. RGB channels follow the same
// rule as neon_limit.h (finite non-negative <= 2.0 unchanged; > 2.0 or +Inf scaled
// so the strongest channel is 1.0 keeping hue; non-finite or negative -> 0.0).
// Alpha (.w) stays bit-for-bit in [0.0, 1.0], becomes 0.0 if non-finite or < 0.0,
// and 1.0 if > 1.0. CarConfig and saves are never modified.

#include <cmath>
#include <cstdint>
#include <cstring>

#include "neon_limit.h"

namespace mcla::window_tint_limit {

inline constexpr uint32_t kTintSlotCount = 9;
inline constexpr uint32_t kTintStride = 16;

// Limits one RGBA tint entry. Returns false and copies exact bits when RGB is
// finite in [0.0, 2.0] and alpha is finite in [0.0, 1.0].
inline bool LimitTintRgba(const float in[4], float out[4]) {
    const bool rgb_changed = mcla::neon_limit::LimitNeonRgb(in, out);
    const float a = in[3];
    bool a_changed = false;
    if (!std::isfinite(a) || a < 0.0f) {
        out[3] = 0.0f;
        a_changed = true;
    } else if (a > 1.0f) {
        out[3] = 1.0f;
        a_changed = true;
    } else {
        std::memcpy(&out[3], &a, sizeof(float));
    }
    return rgb_changed || a_changed;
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

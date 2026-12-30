#pragma once
//
// Limits out-of-range neon colour and intensity values where the game builds its
// neon lights and glow volumes (hooks/neon_limit.cpp). Pure: no ReXGlue, no
// guest memory; neon_limit_test.cpp checks it alone.
//
// A neon's colour times its intensity is limited per place: at or below that
// place's ceiling it passes through bit-for-bit unchanged; above it, the
// strongest channel is scaled in double to the ceiling with the hue kept, so a
// bigger value never gives a darker picture. Non-finite or negative values
// become 0.0 (with +Inf counting as the strongest channel) under the older
// sanitization rule below. Falloff (.w) is replaced with 1.0 only when not finite.
//
// LimitNeonRgb and LimitNeonColorIntensity keep their old 2.0 -> 1.0 rule:
// window_tint_limit.h uses LimitNeonRgb, and the comparison switch uses the
// old colour-intensity rule.
//
// The three guest sites covered:
//   1. sub_823CFCE0 (0x823D0078): driver interior neon light (neonLightColor_Falloff)
//   2. sub_823553F8 (0x82355BB8, 0x82356084): exterior underglow light (+560) and
//      its four bounce tubes (+568)
//   3. sub_823523C0 (0x823527EC): exterior (+2656/+2680) and interior (+2960/+2984)
//      glow volumes / cabin trim
// CarConfig, saves and network packets are never modified.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace mcla::neon_limit {

inline constexpr float kMaxChannel = 2.0f;
inline constexpr float kDefaultFalloff = 1.0f;

// Per-place ceilings on (colour x intensity). The garage's brightest neon is
// colour 1.0 x intensity 2.0 = 2.0; the driver light and the interior glow keep
// that ceiling, so a value outside the garage's range lights the cabin and the
// driver like the garage's brightest neon. The exterior light and its glow go to
// 16.0: in night pictures of an orange neon the road kept a colour with no white
// pixels at 16 and had a white centre from 32. The same light falls on nearby
// cars, whose cabins it floods at 256 and only tints faintly at 16.
inline constexpr float kDriverRgbCeiling = 2.0f;
inline constexpr float kExteriorRgbCeiling = 16.0f;
inline constexpr float kGlowExtRgbCeiling = 16.0f;
inline constexpr float kGlowIntRgbCeiling = 2.0f;

struct NeonRules {
    bool limit_off = false;
    bool legacy = false;
    float driver_ceiling = kDriverRgbCeiling;
    float exterior_ceiling = kExteriorRgbCeiling;
    float glow_ext_ceiling = kGlowExtRgbCeiling;
    float glow_int_ceiling = kGlowIntRgbCeiling;
};

// Guest struct offsets verified against sub_823CFCE0, sub_823553F8 and sub_823523C0.
inline constexpr uint32_t kThisRecord = 20;
inline constexpr uint32_t kThisEffectScale = 268;
inline constexpr uint32_t kThisExtPulse = 404;
inline constexpr uint32_t kThisIntPulse = 408;
inline constexpr uint32_t kThisExtLight = 560;
inline constexpr uint32_t kThisBounceLights = 568;
inline constexpr uint32_t kThisExtGlowColor = 2656;
inline constexpr uint32_t kThisExtGlowStrength = 2680;
inline constexpr uint32_t kThisIntGlowColor = 2960;
inline constexpr uint32_t kThisIntGlowStrength = 2984;

inline constexpr uint32_t kRecordEffect = 12;
inline constexpr uint32_t kRecordEffectBias = 16;
inline constexpr uint32_t kRecordConfig = 132;

inline constexpr uint32_t kCfgExtColor = 80;
inline constexpr uint32_t kCfgIntColor = 96;
inline constexpr uint32_t kCfgExtIntensity = 368;
inline constexpr uint32_t kCfgIntIntensity = 372;

inline constexpr uint32_t kCustExtColor = 16;
inline constexpr uint32_t kCustIntColor = 32;
inline constexpr uint32_t kCustExtIntensity = 304;
inline constexpr uint32_t kCustIntIntensity = 308;

inline constexpr uint32_t kLightColour = 144;
inline constexpr uint32_t kBounceStride = 160;
inline constexpr uint32_t kBounceCount = 4;

inline constexpr float kExtGlowFactor = 0.3f;

inline constexpr bool PlausiblePtr(uint32_t p) { return p >= 0x10000u && p < 0xE0000000u; }

inline float LimitFalloff(float w) { return std::isfinite(w) ? w : kDefaultFalloff; }

inline float SanitizeScale(float s) { return std::isfinite(s) && s >= 0.0f ? s : 0.0f; }

// Limits an RGB triple. Returns false and copies input bits verbatim when every
// channel is finite, >= 0.0 and <= 2.0. Returns true when any channel changed.
inline bool LimitNeonRgb(const float in[3], float out[3]) {
    bool all_ok = true;
    bool has_pos_inf = false;
    for (int i = 0; i < 3; ++i) {
        const float v = in[i];
        if (!std::isfinite(v)) {
            all_ok = false;
            if (std::isinf(v) && v > 0.0f) has_pos_inf = true;
        } else if (v < 0.0f || v > kMaxChannel) {
            all_ok = false;
        }
    }
    if (all_ok) {
        std::memcpy(out, in, 3 * sizeof(float));
        return false;
    }
    if (has_pos_inf) {
        for (int i = 0; i < 3; ++i) {
            out[i] = (std::isinf(in[i]) && in[i] > 0.0f) ? 1.0f : 0.0f;
        }
        return true;
    }
    float s[3];
    float peak = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float v = in[i];
        s[i] = (std::isfinite(v) && v >= 0.0f) ? v : 0.0f;
        if (s[i] > peak) peak = s[i];
    }
    if (peak > kMaxChannel) {
        const double denom = static_cast<double>(peak);
        for (int i = 0; i < 3; ++i) {
            out[i] = static_cast<float>(static_cast<double>(s[i]) / denom);
        }
    } else {
        std::memcpy(out, s, 3 * sizeof(float));
    }
    return true;
}

// Limits (color * intensity) in double precision so huge finite products keep
// their hue instead of overflowing to +Inf. Returns false when every channel of
// color and intensity is finite, >= 0.0 and every product channel is <= 2.0
// (callers then leave the guest's own float32 result untouched, bit for bit).
inline bool LimitNeonColorIntensity(const float color[3], float intensity, float out[3]) {
    bool inputs_valid = std::isfinite(intensity) && intensity >= 0.0f;
    bool has_pos_inf = false;
    for (int i = 0; i < 3; ++i) {
        const float v = color[i];
        if (!std::isfinite(v)) {
            inputs_valid = false;
            if (std::isinf(v) && v > 0.0f) has_pos_inf = true;
        } else if (v < 0.0f) {
            inputs_valid = false;
        }
    }

    if (inputs_valid) {
        const double scale = static_cast<double>(intensity);
        double prod[3];
        double peak = 0.0;
        for (int i = 0; i < 3; ++i) {
            prod[i] = static_cast<double>(color[i]) * scale;
            if (prod[i] > peak) peak = prod[i];
        }
        if (peak <= static_cast<double>(kMaxChannel)) {
            for (int i = 0; i < 3; ++i) out[i] = color[i] * intensity;
            return false;
        }
        for (int i = 0; i < 3; ++i) {
            out[i] = static_cast<float>(prod[i] / peak);
        }
        return true;
    }

    if (!std::isfinite(intensity)) {
        if (std::isinf(intensity) && intensity > 0.0f) {
            if (has_pos_inf) {
                for (int i = 0; i < 3; ++i) {
                    out[i] = (std::isinf(color[i]) && color[i] > 0.0f) ? 1.0f : 0.0f;
                }
                return true;
            }
            float s[3];
            float peak = 0.0f;
            for (int i = 0; i < 3; ++i) {
                const float v = color[i];
                s[i] = (std::isfinite(v) && v > 0.0f) ? v : 0.0f;
                if (s[i] > peak) peak = s[i];
            }
            if (peak > 0.0f) {
                const double denom = static_cast<double>(peak);
                for (int i = 0; i < 3; ++i) {
                    out[i] = static_cast<float>(static_cast<double>(s[i]) / denom);
                }
            } else {
                out[0] = out[1] = out[2] = 0.0f;
            }
            return true;
        }
        out[0] = out[1] = out[2] = 0.0f;
        return true;
    }

    if (intensity <= 0.0f) {
        out[0] = out[1] = out[2] = 0.0f;
        return true;
    }

    if (has_pos_inf) {
        for (int i = 0; i < 3; ++i) {
            out[i] = (std::isinf(color[i]) && color[i] > 0.0f) ? 1.0f : 0.0f;
        }
        return true;
    }

    const double scale = static_cast<double>(intensity);
    double prod[3];
    double peak = 0.0;
    for (int i = 0; i < 3; ++i) {
        const float v = color[i];
        prod[i] = (std::isfinite(v) && v >= 0.0f) ? (static_cast<double>(v) * scale) : 0.0;
        if (prod[i] > peak) peak = prod[i];
    }
    if (peak > static_cast<double>(kMaxChannel)) {
        for (int i = 0; i < 3; ++i) {
            out[i] = static_cast<float>(prod[i] / peak);
        }
    } else {
        for (int i = 0; i < 3; ++i) {
            const float v = color[i];
            out[i] = (std::isfinite(v) && v >= 0.0f) ? (v * intensity) : 0.0f;
        }
    }
    return true;
}

// Limits (color * intensity) to `ceiling`. Returns false and writes the game's
// float32 product when every input is valid and every product channel is at or
// below the ceiling. A valid product above it is scaled in double so the
// strongest channel lands on the ceiling, keeping the hue. Invalid inputs take
// the old LimitNeonColorIntensity path unchanged.
inline bool LimitNeonColorIntensityCeil(const float color[3], float intensity, float out[3], float ceiling) {
    bool inputs_valid = std::isfinite(intensity) && intensity >= 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float v = color[i];
        if (!std::isfinite(v) || v < 0.0f) {
            inputs_valid = false;
        }
    }

    if (!inputs_valid) return LimitNeonColorIntensity(color, intensity, out);

    const double scale = static_cast<double>(intensity);
    double prod[3];
    double peak = 0.0;
    for (int i = 0; i < 3; ++i) {
        const float v = color[i];
        prod[i] = (std::isfinite(v) && v >= 0.0f) ? (static_cast<double>(v) * scale) : 0.0;
        if (prod[i] > peak) peak = prod[i];
    }
    if (peak <= static_cast<double>(ceiling)) {
        for (int i = 0; i < 3; ++i) out[i] = color[i] * intensity;
        return false;
    }
    const double factor = static_cast<double>(ceiling) / peak;
    for (int i = 0; i < 3; ++i) out[i] = static_cast<float>(prod[i] * factor);
    return true;
}

namespace detail {

template <class Mem>
inline void SanitizeFalloffSlot(Mem& mem, uint32_t addr) {
    const float w = mem.F32(addr);
    if (!std::isfinite(w)) {
        mem.WriteF32(addr, LimitFalloff(w));
    }
}

template <class Mem>
inline void SanitizeStoredRgbIfInvalid(Mem& mem, uint32_t addr) {
    float cur[3] = {mem.F32(addr), mem.F32(addr + 4u), mem.F32(addr + 8u)};
    bool bad = false;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(cur[i]) || cur[i] < 0.0f) bad = true;
    }
    if (!bad) return;
    float fixed[3];
    LimitNeonRgb(cur, fixed);
    for (uint32_t i = 0; i < 3; ++i) {
        mem.WriteF32(addr + 4u * i, fixed[i]);
    }
}

}  // namespace detail

// Site 1: sub_823CFCE0 at 0x823D0078, right before SetVar for neonLightColor_Falloff.
// Leaves valid cars' RGB and finite falloff bit-for-bit untouched.
template <class Mem>
inline void ApplyDriverNeonLimit(Mem& mem, uint32_t out_vec4, uint32_t cfg, uint32_t record,
                                 const NeonRules& rules = NeonRules{}) {
    if (rules.limit_off) return;
    if (!PlausiblePtr(out_vec4)) return;
    detail::SanitizeFalloffSlot(mem, out_vec4 + 12u);

    if (!PlausiblePtr(cfg) || !PlausiblePtr(record)) {
        float rgb[3] = {mem.F32(out_vec4), mem.F32(out_vec4 + 4u), mem.F32(out_vec4 + 8u)};
        float limited[3];
        if (LimitNeonRgb(rgb, limited)) {
            for (uint32_t i = 0; i < 3; ++i) mem.WriteF32(out_vec4 + 4u * i, limited[i]);
        }
        return;
    }

    const float cfg_rgb[3] = {
        mem.F32(cfg + kCfgIntColor),
        mem.F32(cfg + kCfgIntColor + 4u),
        mem.F32(cfg + kCfgIntColor + 8u),
    };
    const float intensity = mem.F32(cfg + kCfgIntIntensity);
    float limited[3];
    const bool changed = rules.legacy ? LimitNeonColorIntensity(cfg_rgb, intensity, limited)
                                      : LimitNeonColorIntensityCeil(cfg_rgb, intensity, limited, rules.driver_ceiling);
    if (!changed) {
        detail::SanitizeStoredRgbIfInvalid(mem, out_vec4);
        return;
    }

    float scale = 0.0f;
    const uint32_t eff_raw = mem.U32(record + kRecordEffect);
    if (eff_raw > kRecordEffectBias) {
        const uint32_t eff = eff_raw - kRecordEffectBias;
        if (PlausiblePtr(eff)) {
            const float pulse = mem.F32(eff + kThisIntPulse);
            const float effect = mem.F32(eff + kThisEffectScale);
            scale = SanitizeScale(pulse * effect);
        }
    }
    for (uint32_t i = 0; i < 3; ++i) {
        mem.WriteF32(out_vec4 + 4u * i, limited[i] * scale);
    }
}

// Site 2: sub_823553F8 at 0x82356084, after the exterior underglow (+560) and
// four bounce tubes (+568) are written and before they are submitted or sampled.
template <class Mem>
inline void ApplyExteriorNeonLimit(Mem& mem, uint32_t self, uint32_t enabled, float fade,
                                   const NeonRules& rules = NeonRules{}) {
    if (rules.limit_off) return;
    if (!PlausiblePtr(self)) return;
    const uint32_t record = mem.U32(self + kThisRecord);
    if (!PlausiblePtr(record)) return;
    const uint32_t cfg = mem.U32(record + kRecordConfig);
    if (!PlausiblePtr(cfg)) return;

    const uint32_t ext_light = mem.U32(self + kThisExtLight);
    const uint32_t bounce = mem.U32(self + kThisBounceLights);

    const float cfg_rgb[3] = {
        mem.F32(cfg + kCfgExtColor),
        mem.F32(cfg + kCfgExtColor + 4u),
        mem.F32(cfg + kCfgExtColor + 8u),
    };
    const float intensity = mem.F32(cfg + kCfgExtIntensity);
    float limited[3];
    const bool changed = rules.legacy ? LimitNeonColorIntensity(cfg_rgb, intensity, limited)
                                      : LimitNeonColorIntensityCeil(cfg_rgb, intensity, limited, rules.exterior_ceiling);

    const float scale = changed ? SanitizeScale(mem.F32(self + kThisExtPulse) * fade) : 0.0f;
    auto update_light = [&](uint32_t colour_addr) {
        detail::SanitizeFalloffSlot(mem, colour_addr + 12u);
        if (changed) {
            for (uint32_t i = 0; i < 3; ++i) {
                mem.WriteF32(colour_addr + 4u * i, limited[i] * scale);
            }
        } else {
            detail::SanitizeStoredRgbIfInvalid(mem, colour_addr);
        }
    };

    if (enabled != 0u && PlausiblePtr(ext_light)) {
        update_light(ext_light + kLightColour);
    }
    if (PlausiblePtr(bounce)) {
        for (uint32_t t = 0; t < kBounceCount; ++t) {
            update_light(bounce + t * kBounceStride + kLightColour);
        }
    }
}

// Site 3: sub_823523C0 at 0x823527EC, after writing exterior (+2656/+2680) and
// interior (+2960/+2984) glow volumes / cabin trim.
template <class Mem>
inline void ApplyGlowVolumeNeonLimit(Mem& mem, uint32_t self, uint32_t cust,
                                     const NeonRules& rules = NeonRules{}) {
    if (rules.limit_off) return;
    if (!PlausiblePtr(self) || !PlausiblePtr(cust)) return;
    const float effect = mem.F32(self + kThisEffectScale);

    auto limit_pair = [&](uint32_t cust_rgb_off, uint32_t cust_int_off, uint32_t pulse_off,
                          float factor, uint32_t dst_rgb_off, uint32_t dst_str_off, float ceiling) {
        detail::SanitizeFalloffSlot(mem, self + dst_rgb_off + 12u);
        const float cfg_rgb[3] = {
            mem.F32(cust + cust_rgb_off),
            mem.F32(cust + cust_rgb_off + 4u),
            mem.F32(cust + cust_rgb_off + 8u),
        };
        const float intensity = mem.F32(cust + cust_int_off);
        float limited[3];
        const bool changed = rules.legacy ? LimitNeonColorIntensity(cfg_rgb, intensity, limited)
                                          : LimitNeonColorIntensityCeil(cfg_rgb, intensity, limited, ceiling);
        if (!changed) {
            detail::SanitizeStoredRgbIfInvalid(mem, self + dst_rgb_off);
            const float s = mem.F32(self + dst_str_off);
            if (!std::isfinite(s) || s < 0.0f) mem.WriteF32(self + dst_str_off, 0.0f);
            return;
        }
        const float scale = SanitizeScale(mem.F32(self + pulse_off) * effect * factor);
        for (uint32_t i = 0; i < 3; ++i) {
            mem.WriteF32(self + dst_rgb_off + 4u * i, limited[i]);
        }
        mem.WriteF32(self + dst_str_off, scale);
    };

    limit_pair(kCustExtColor, kCustExtIntensity, kThisExtPulse, kExtGlowFactor,
               kThisExtGlowColor, kThisExtGlowStrength, rules.glow_ext_ceiling);
    limit_pair(kCustIntColor, kCustIntIntensity, kThisIntPulse, 1.0f,
               kThisIntGlowColor, kThisIntGlowStrength, rules.glow_int_ceiling);
}

}  // namespace mcla::neon_limit

// Host checks for the neon colour/intensity limiter (src/mc_engine/hooks/neon_limit.h).
// No ReXGlue, no GPU, no game; exits 0 when every check passes.
//
//   cmake --build <build dir> --target larecomp_neon_limit_test
//   <build dir>/larecomp_neon_limit_test

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <string>

#include "neon_limit.h"

namespace {

namespace nl = mcla::neon_limit;

int g_checks = 0;
int g_failed = 0;

uint32_t Bits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

void Check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAILED: %s\n", what.c_str());
    }
}

void CheckNear(double got, double want, double tol, const std::string& what) {
    ++g_checks;
    if (!(std::fabs(got - want) <= tol)) {
        ++g_failed;
        std::printf("FAILED: %s: got %.9g, want %.9g (tol %.3g)\n", what.c_str(), got, want, tol);
    }
}

struct FakeMem {
    std::map<uint32_t, uint32_t> u32;
    std::map<uint32_t, uint32_t> f32_bits;

    uint32_t U32(uint32_t a) const {
        const auto it = u32.find(a);
        return it == u32.end() ? 0u : it->second;
    }
    float F32(uint32_t a) const {
        const auto it = f32_bits.find(a);
        if (it == f32_bits.end()) return 0.0f;
        float f = 0.0f;
        std::memcpy(&f, &it->second, sizeof(f));
        return f;
    }
    uint32_t F32Bits(uint32_t a) const {
        const auto it = f32_bits.find(a);
        return it == f32_bits.end() ? 0u : it->second;
    }
    void WriteF32(uint32_t a, float v) { f32_bits[a] = Bits(v); }
};

void CheckRgbRules() {
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // Rule 1: finite, >= 0, <= 2.0 stay bit-for-bit identical (including 2.0 boundary).
    {
        const float cases[][3] = {
            {0.0f, 0.0f, 0.0f},
            {1.0f, 0.4784314f, 0.0f},
            {2.0f, 0.29803923f, 0.0f},
            {2.0f, 2.0f, 2.0f},
            {0.0001f, 1.9999999f, 0.5f},
        };
        for (const auto& c : cases) {
            float out[3] = {-9.0f, -9.0f, -9.0f};
            Check(!nl::LimitNeonRgb(c, out), "valid <= 2.0 returns unchanged");
            for (int i = 0; i < 3; ++i) {
                Check(Bits(out[i]) == Bits(c[i]), "valid <= 2.0 preserved bit-for-bit");
            }
        }
    }

    // Rule 2: > 2.0 scales strongest channel to 1.0 while keeping hue.
    {
        const float c[3] = {2.0001f, 1.00005f, 0.500025f};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "just above 2.0 triggers scaling");
        Check(out[0] == 1.0f, "strongest channel scales to 1.0");
        CheckNear(out[1], 0.5, 1e-6, "green channel preserves ratio");
        CheckNear(out[2], 0.25, 1e-6, "blue channel preserves ratio");
    }
    {
        const float c[3] = {188.74f, 0.1098f, 0.0625f};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "large red triggers scaling");
        Check(out[0] == 1.0f, "large red peak becomes 1.0");
        CheckNear(out[1], 0.1098 / 188.74, 1e-7, "large red keeps g/r hue");
        CheckNear(out[2], 0.0625 / 188.74, 1e-7, "large red keeps b/r hue");
    }
    {
        const float c[3] = {256.0f, 256.0f, 256.0f};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "equal > 2.0 triggers scaling");
        Check(out[0] == 1.0f && out[1] == 1.0f && out[2] == 1.0f, "equal > 2.0 becomes (1, 1, 1)");
    }

    // Rule 3: negative or NaN or -Inf becomes 0.0.
    {
        const float c[3] = {-1.0f, 1.5f, 0.5f};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "negative channel triggers change");
        Check(out[0] == 0.0f && Bits(out[1]) == Bits(1.5f) && Bits(out[2]) == Bits(0.5f),
              "negative becomes 0 while valid channels <= 2.0 stay bit-for-bit");
    }
    {
        const float c[3] = {-5.0f, 4.0f, 2.0f};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "negative + > 2.0 triggers scaling");
        Check(out[0] == 0.0f && out[1] == 1.0f && out[2] == 0.5f,
              "negative becomes 0 and remaining > 2.0 scales to max 1.0");
    }
    {
        const float c[3] = {nan, -inf, 1.25f};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "NaN and -Inf trigger change");
        Check(out[0] == 0.0f && out[1] == 0.0f && Bits(out[2]) == Bits(1.25f),
              "NaN and -Inf become 0");
    }
    {
        const float c[3] = {nan, 10.0f, 5.0f};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "NaN + > 2.0 triggers scaling");
        Check(out[0] == 0.0f && out[1] == 1.0f && out[2] == 0.5f,
              "NaN becomes 0 while finite > 2.0 scales to max 1.0");
    }

    // Rule 4: +Inf counts as the strongest channel (single and tied).
    {
        const float c[3] = {inf, 100.0f, 1.0f};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "+Inf triggers scaling");
        Check(out[0] == 1.0f && out[1] == 0.0f && out[2] == 0.0f,
              "single +Inf becomes 1 and finite channels become 0");
    }
    {
        const float c[3] = {inf, 50.0f, inf};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "tied +Inf triggers scaling");
        Check(out[0] == 1.0f && out[1] == 0.0f && out[2] == 1.0f,
              "tied +Inf channels both become 1 and finite becomes 0");
    }
    {
        const float c[3] = {-inf, inf, nan};
        float out[3];
        Check(nl::LimitNeonRgb(c, out), "+Inf with -Inf and NaN");
        Check(out[0] == 0.0f && out[1] == 1.0f && out[2] == 0.0f,
              "+Inf wins over -Inf and NaN");
    }
}

void CheckColorIntensityRules() {
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // Preset with intensity 2.0 stays unchanged.
    {
        const float col[3] = {1.0f, 0.149f, 0.0f};
        float out[3];
        Check(!nl::LimitNeonColorIntensity(col, 2.0f, out), "intensity 2.0 within <= 2.0 stays untouched");
        Check(Bits(out[0]) == Bits(2.0f), "product matches");
    }

    // Huge color * huge intensity keeps hue even when float32 product would overflow to +Inf.
    {
        const float col[3] = {1.0e30f, 2.5e29f, 0.0f};
        float out[3];
        Check(nl::LimitNeonColorIntensity(col, 1.0e30f, out), "overflowing product is limited");
        Check(out[0] == 1.0f, "strongest channel is 1.0");
        CheckNear(out[1], 0.25, 1e-6, "hue survives float32 overflow via double");
        Check(out[2] == 0.0f, "zero stays zero");
    }

    // Extreme edited interior neon (188.74, 0.1098, 0.0625) * 64071.5.
    {
        const float col[3] = {188.74f, 0.1098f, 0.0625f};
        float out[3];
        Check(nl::LimitNeonColorIntensity(col, 64071.5f, out), "extreme product is limited");
        Check(out[0] == 1.0f, "peak is 1.0");
        CheckNear(out[1], 0.1098 / 188.74, 1e-7, "green hue kept");
        CheckNear(out[2], 0.0625 / 188.74, 1e-7, "blue hue kept");
    }

    // +Inf intensity preserves finite hue; NaN or negative intensity becomes 0.
    {
        const float col[3] = {0.5f, 1.0f, 0.25f};
        float out[3];
        Check(nl::LimitNeonColorIntensity(col, inf, out), "+Inf intensity limited");
        Check(out[0] == 0.5f && out[1] == 1.0f && out[2] == 0.25f, "+Inf intensity normalizes finite hue");
        Check(nl::LimitNeonColorIntensity(col, nan, out), "NaN intensity limited");
        Check(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f, "NaN intensity becomes 0");
        Check(nl::LimitNeonColorIntensity(col, -1.0f, out), "negative intensity limited");
        Check(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f, "negative intensity becomes 0");
    }

    // 0 intensity with NaN color must still clear (0 * NaN would be NaN in guest).
    {
        const float col[3] = {nan, 1.0f, 0.0f};
        float out[3];
        Check(nl::LimitNeonColorIntensity(col, 0.0f, out), "0 * NaN triggers clear");
        Check(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f, "0 * NaN becomes 0");
    }
}

void CheckFalloffRule() {
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // Falloff is touched ONLY if not finite.
    const float finite_vals[] = {0.0f, 1.0f, -2.5f, 8.456e37f, 1e-30f};
    for (float w : finite_vals) {
        Check(Bits(nl::LimitFalloff(w)) == Bits(w), "finite falloff kept bit-for-bit");
    }
    Check(nl::LimitFalloff(nan) == 1.0f, "NaN falloff becomes 1.0");
    Check(nl::LimitFalloff(inf) == 1.0f, "+Inf falloff becomes 1.0");
    Check(nl::LimitFalloff(-inf) == 1.0f, "-Inf falloff becomes 1.0");
}

void CheckGuestHookSites() {
    constexpr uint32_t kSelf = 0x40000000u;
    constexpr uint32_t kRecord = 0x40002000u;
    constexpr uint32_t kCfg = 0x40003000u;
    constexpr uint32_t kCust = kCfg + 64u;
    constexpr uint32_t kExtLight = 0x40005000u;
    constexpr uint32_t kBounce = 0x40006000u;
    constexpr uint32_t kOutVec = 0x40008000u;
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // 1. Valid car (intensity 2.0): all 3 sites leave guest values bit-for-bit identical.
    {
        FakeMem mem;
        mem.u32[kSelf + nl::kThisRecord] = kRecord;
        mem.u32[kSelf + nl::kThisExtLight] = kExtLight;
        mem.u32[kSelf + nl::kThisBounceLights] = kBounce;
        mem.u32[kRecord + nl::kRecordEffect] = kSelf + nl::kRecordEffectBias;
        mem.u32[kRecord + nl::kRecordConfig] = kCfg;
        mem.WriteF32(kSelf + nl::kThisEffectScale, 1.0f);
        mem.WriteF32(kSelf + nl::kThisExtPulse, 0.8f);
        mem.WriteF32(kSelf + nl::kThisIntPulse, 0.6f);

        mem.WriteF32(kCfg + nl::kCfgExtColor, 1.0f);
        mem.WriteF32(kCfg + nl::kCfgExtColor + 4u, 0.149f);
        mem.WriteF32(kCfg + nl::kCfgExtColor + 8u, 0.0f);
        mem.WriteF32(kCfg + nl::kCfgExtIntensity, 2.0f);

        mem.WriteF32(kCfg + nl::kCfgIntColor, 1.0f);
        mem.WriteF32(kCfg + nl::kCfgIntColor + 4u, 0.149f);
        mem.WriteF32(kCfg + nl::kCfgIntColor + 8u, 0.0f);
        mem.WriteF32(kCfg + nl::kCfgIntIntensity, 2.0f);

        // Pre-populate exact sentinel outputs to prove no re-write / float drift.
        const float drv_in[4] = {1.2000001f, 0.1788001f, 0.0f, 1.0f};
        for (uint32_t i = 0; i < 4; ++i) mem.WriteF32(kOutVec + 4u * i, drv_in[i]);
        nl::ApplyDriverNeonLimit(mem, kOutVec, kCfg, kRecord);
        for (uint32_t i = 0; i < 4; ++i) {
            Check(mem.F32Bits(kOutVec + 4u * i) == Bits(drv_in[i]), "driver hook leaves <= 2.0 bit-for-bit");
        }

        const float ext_in[4] = {0.3200001f, 0.0476801f, 0.0f, 1.0f};
        for (uint32_t i = 0; i < 4; ++i) mem.WriteF32(kExtLight + nl::kLightColour + 4u * i, ext_in[i]);
        for (uint32_t t = 0; t < nl::kBounceCount; ++t) {
            for (uint32_t i = 0; i < 4; ++i) {
                mem.WriteF32(kBounce + t * nl::kBounceStride + nl::kLightColour + 4u * i, ext_in[i]);
            }
        }
        nl::ApplyExteriorNeonLimit(mem, kSelf, 1u, 0.2f);
        for (uint32_t i = 0; i < 4; ++i) {
            Check(mem.F32Bits(kExtLight + nl::kLightColour + 4u * i) == Bits(ext_in[i]),
                  "exterior hook leaves <= 2.0 bit-for-bit");
        }

        mem.WriteF32(kSelf + nl::kThisExtGlowColor, 1.0f);
        mem.WriteF32(kSelf + nl::kThisExtGlowColor + 4u, 0.149f);
        mem.WriteF32(kSelf + nl::kThisExtGlowColor + 8u, 0.0f);
        mem.WriteF32(kSelf + nl::kThisExtGlowColor + 12u, 1.0f);
        mem.WriteF32(kSelf + nl::kThisExtGlowStrength, 0.4800001f);
        mem.WriteF32(kSelf + nl::kThisIntGlowColor, 1.0f);
        mem.WriteF32(kSelf + nl::kThisIntGlowColor + 4u, 0.149f);
        mem.WriteF32(kSelf + nl::kThisIntGlowColor + 8u, 0.0f);
        mem.WriteF32(kSelf + nl::kThisIntGlowColor + 12u, 1.0f);
        mem.WriteF32(kSelf + nl::kThisIntGlowStrength, 1.2000001f);
        nl::ApplyGlowVolumeNeonLimit(mem, kSelf, kCust);
        Check(mem.F32Bits(kSelf + nl::kThisExtGlowStrength) == Bits(0.4800001f),
              "glow hook leaves ext <= 2.0 bit-for-bit");
        Check(mem.F32Bits(kSelf + nl::kThisIntGlowStrength) == Bits(1.2000001f),
              "glow hook leaves int <= 2.0 bit-for-bit");
    }

    // 2. Out-of-range car: all 3 sites limit output while CarConfig stays untouched.
    {
        FakeMem mem;
        mem.u32[kSelf + nl::kThisRecord] = kRecord;
        mem.u32[kSelf + nl::kThisExtLight] = kExtLight;
        mem.u32[kSelf + nl::kThisBounceLights] = kBounce;
        mem.u32[kRecord + nl::kRecordEffect] = kSelf + nl::kRecordEffectBias;
        mem.u32[kRecord + nl::kRecordConfig] = kCfg;
        mem.WriteF32(kSelf + nl::kThisEffectScale, 1.0f);
        mem.WriteF32(kSelf + nl::kThisExtPulse, 0.5f);
        mem.WriteF32(kSelf + nl::kThisIntPulse, 0.75f);

        mem.WriteF32(kCfg + nl::kCfgExtColor, 256.0f);
        mem.WriteF32(kCfg + nl::kCfgExtColor + 4u, 256.0f);
        mem.WriteF32(kCfg + nl::kCfgExtColor + 8u, 256.0f);
        mem.WriteF32(kCfg + nl::kCfgExtIntensity, 1.0f);

        mem.WriteF32(kCfg + nl::kCfgIntColor, 188.74f);
        mem.WriteF32(kCfg + nl::kCfgIntColor + 4u, 0.1098f);
        mem.WriteF32(kCfg + nl::kCfgIntColor + 8u, 0.0625f);
        mem.WriteF32(kCfg + nl::kCfgIntIntensity, 64071.5f);

        mem.WriteF32(kOutVec, 9.0e6f);
        mem.WriteF32(kOutVec + 4u, 5000.0f);
        mem.WriteF32(kOutVec + 8u, 3000.0f);
        mem.WriteF32(kOutVec + 12u, nan);
        nl::ApplyDriverNeonLimit(mem, kOutVec, kCfg, kRecord);
        CheckNear(mem.F32(kOutVec), 0.75, 1e-6, "driver red scaled to 1.0 * pulse");
        CheckNear(mem.F32(kOutVec + 4u), 0.75 * (0.1098 / 188.74), 1e-7, "driver green keeps hue");
        Check(mem.F32(kOutVec + 12u) == 1.0f, "driver NaN falloff replaced with 1.0");

        // Exterior underglow (256, 256, 256) * 1.0 -> (1, 1, 1) * pulse(0.5) * fade(0.2) = (0.1, 0.1, 0.1).
        mem.WriteF32(kExtLight + nl::kLightColour + 12u, nan);
        nl::ApplyExteriorNeonLimit(mem, kSelf, 1u, 0.2f);
        CheckNear(mem.F32(kExtLight + nl::kLightColour), 0.1, 1e-6, "ext light scaled to garage max * pulse * fade");
        CheckNear(mem.F32(kExtLight + nl::kLightColour + 4u), 0.1, 1e-6, "ext light green");
        CheckNear(mem.F32(kExtLight + nl::kLightColour + 8u), 0.1, 1e-6, "ext light blue");
        Check(mem.F32(kExtLight + nl::kLightColour + 12u) == 1.0f, "ext light NaN falloff replaced");
        for (uint32_t t = 0; t < nl::kBounceCount; ++t) {
            CheckNear(mem.F32(kBounce + t * nl::kBounceStride + nl::kLightColour), 0.1, 1e-6,
                      "bounce tube " + std::to_string(t) + " scaled");
        }

        // Glow volumes / cabin trim.
        nl::ApplyGlowVolumeNeonLimit(mem, kSelf, kCust);
        CheckNear(mem.F32(kSelf + nl::kThisExtGlowColor), 1.0, 1e-6, "ext glow rgb limited to 1.0");
        CheckNear(mem.F32(kSelf + nl::kThisExtGlowStrength), 0.5 * 1.0 * 0.3, 1e-6, "ext glow strength = pulse * effect * 0.3");
        CheckNear(mem.F32(kSelf + nl::kThisIntGlowColor), 1.0, 1e-6, "int glow red limited to 1.0");
        CheckNear(mem.F32(kSelf + nl::kThisIntGlowColor + 4u), 0.1098 / 188.74, 1e-7, "int glow green keeps hue");
        CheckNear(mem.F32(kSelf + nl::kThisIntGlowStrength), 0.75, 1e-6, "int glow strength = pulse * effect");

        // CarConfig is never mutated.
        Check(mem.F32(kCfg + nl::kCfgExtColor) == 256.0f, "CarConfig ExtNeonColor untouched");
        Check(mem.F32(kCfg + nl::kCfgIntIntensity) == 64071.5f, "CarConfig IntNeonIntensity untouched");
    }
}

}  // namespace

int main() {
    CheckRgbRules();
    CheckColorIntensityRules();
    CheckFalloffRule();
    CheckGuestHookSites();
    std::printf("neon_limit_test: %d check(s), %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

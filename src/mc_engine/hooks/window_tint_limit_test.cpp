// Host checks for the window/glass tint limiter (src/mc_engine/hooks/window_tint_limit.h).
// No ReXGlue, no GPU, no game; exits 0 when every check passes.
//
//   cmake --build <build dir> --target larecomp_window_tint_limit_test
//   <build dir>/larecomp_window_tint_limit_test

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <string>

#include "window_tint_limit.h"

namespace {

namespace wt = mcla::window_tint_limit;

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

struct FakeMem {
    std::map<uint32_t, uint32_t> f32_bits;
    int writes = 0;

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
    void WriteF32(uint32_t a, float v) {
        f32_bits[a] = Bits(v);
        ++writes;
    }
};

void CheckRgbaRules() {
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // Valid stock/garage tints stay bit-for-bit untouched.
    {
        const float cases[][4] = {
            {0.0f, 0.0035f, 0.005f, 0.372f},
            {0.9882f, 0.0706f, 0.0627f, 0.8118f},
            {0.0f, 0.0f, 0.0f, 0.0f},
            {1.0f, 1.0f, 1.0f, 1.0f},
            {2.0f, 0.5f, 0.0f, 0.5f},
        };
        for (const auto& c : cases) {
            float out[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
            Check(!wt::LimitTintRgba(c, out), "valid tint returns unchanged");
            for (int i = 0; i < 4; ++i) {
                Check(Bits(out[i]) == Bits(c[i]), "valid tint preserved bit-for-bit");
            }
        }
    }

    // NaN RGB becomes 0 while valid alpha stays bit-for-bit.
    {
        const float c[4] = {nan, nan, nan, 0.372f};
        float out[4];
        Check(wt::LimitTintRgba(c, out), "NaN RGB triggers change");
        Check(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f && Bits(out[3]) == Bits(0.372f),
              "NaN RGB becomes 0 with alpha preserved");
    }

    // Huge negative RGB becomes 0 while valid alpha stays bit-for-bit.
    {
        const float c[4] = {-2.458e18f, -2.988f, -5.12f, 0.372f};
        float out[4];
        Check(wt::LimitTintRgba(c, out), "negative RGB triggers change");
        Check(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f && Bits(out[3]) == Bits(0.372f),
              "negative RGB becomes 0 with alpha preserved");
    }

    // Overbright RGB > 2.0 scales strongest channel to 1.0 keeping hue; +Inf counts as strongest.
    {
        const float c[4] = {8.0f, 4.0f, 2.0f, 0.847f};
        float out[4];
        Check(wt::LimitTintRgba(c, out), "overbright RGB triggers scaling");
        Check(out[0] == 1.0f && out[1] == 0.5f && out[2] == 0.25f && Bits(out[3]) == Bits(0.847f),
              "overbright RGB scales to max 1.0 keeping hue");
    }
    {
        const float c[4] = {inf, 10.0f, 0.0f, 0.5f};
        float out[4];
        Check(wt::LimitTintRgba(c, out), "+Inf RGB triggers scaling");
        Check(out[0] == 1.0f && out[1] == 0.0f && out[2] == 0.0f && Bits(out[3]) == Bits(0.5f),
              "+Inf counts as strongest RGB channel");
    }

    // Alpha out-of-range / non-finite clamped to [0, 1].
    {
        const float c_nan[4] = {0.1f, 0.2f, 0.3f, nan};
        const float c_neg[4] = {0.1f, 0.2f, 0.3f, -0.5f};
        const float c_hi[4] = {0.1f, 0.2f, 0.3f, 5.0f};
        const float c_inf[4] = {0.1f, 0.2f, 0.3f, inf};
        float out[4];
        Check(wt::LimitTintRgba(c_nan, out) && out[3] == 0.0f, "NaN alpha becomes 0");
        Check(wt::LimitTintRgba(c_neg, out) && out[3] == 0.0f, "negative alpha becomes 0");
        Check(wt::LimitTintRgba(c_hi, out) && out[3] == 1.0f, "alpha > 1 becomes 1");
        Check(wt::LimitTintRgba(c_inf, out) && out[3] == 0.0f, "+Inf alpha becomes 0");
    }
}

void CheckTintArray() {
    constexpr uint32_t kAddr = 0x40010000u;
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // All 9 valid slots: zero guest writes.
    {
        FakeMem mem;
        for (uint32_t s = 0; s < wt::kTintSlotCount; ++s) {
            mem.f32_bits[kAddr + s * wt::kTintStride + 0u] = Bits(0.0f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 4u] = Bits(0.0035f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 8u] = Bits(0.005f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 12u] = Bits(0.372f);
        }
        wt::ApplyTintArrayLimit(mem, kAddr);
        Check(mem.writes == 0, "valid 9-slot array performs zero guest writes");
    }

    // Mix of NaN window slots (0..3, 8) and valid headlight/taillight slots (4..7).
    {
        FakeMem mem;
        for (uint32_t s = 0; s < wt::kTintSlotCount; ++s) {
            const bool is_win = (s <= 3u || s == 8u);
            mem.f32_bits[kAddr + s * wt::kTintStride + 0u] = Bits(is_win ? nan : 0.9f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 4u] = Bits(is_win ? -1.0e18f : 0.05f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 8u] = Bits(is_win ? nan : 0.05f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 12u] = Bits(is_win ? 0.372f : 0.8f);
        }
        wt::ApplyTintArrayLimit(mem, kAddr);
        Check(mem.writes == 5 * 4, "only the 5 broken slots are rewritten");
        for (uint32_t s = 0; s < wt::kTintSlotCount; ++s) {
            const uint32_t b = kAddr + s * wt::kTintStride;
            if (s <= 3u || s == 8u) {
                Check(mem.F32(b) == 0.0f && mem.F32(b + 4u) == 0.0f && mem.F32(b + 8u) == 0.0f &&
                          mem.F32Bits(b + 12u) == Bits(0.372f),
                      "broken slot " + std::to_string(s) + " sanitized");
            } else {
                Check(mem.F32Bits(b) == Bits(0.9f) && mem.F32Bits(b + 12u) == Bits(0.8f),
                      "valid lamp slot " + std::to_string(s) + " untouched");
            }
        }
    }
}

}  // namespace

int main() {
    CheckRgbaRules();
    CheckTintArray();
    std::printf("window_tint_limit_test: %d check(s), %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

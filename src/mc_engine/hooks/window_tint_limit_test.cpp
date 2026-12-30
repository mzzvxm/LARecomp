// Host checks for the window/glass tint sanitizer (src/mc_engine/hooks/window_tint_limit.h).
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

void CheckFinitePassThrough() {
    // Every finite RGBA tint stays bit-for-bit untouched: stock/garage tints,
    // negative/chrome tints, large positive values, huge negative values, and
    // alpha outside [0, 1] (including -0.0f).
    const float cases[][4] = {
        {0.0f, 0.0035f, 0.005f, 0.372f},
        {0.9882f, 0.0706f, 0.0627f, 0.8118f},
        {-0.0f, 0.0f, 0.0f, -0.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
        {-5.0f, -5.0f, 4.0f, 0.9f},
        {-2.0f, 6.0f, -2.0f, 0.9f},
        {0.0f, 10.0f, 100.0f, 0.9f},
        {0.0f, 0.0f, 1.0e18f, 0.9f},
        {-2.458e18f, -2.988f, -5.12f, 0.372f},
        {0.0f, 0.15f, 0.9f, 5.0f},
        {0.0f, 0.15f, 0.9f, -5.0f},
    };
    for (const auto& c : cases) {
        float out[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
        Check(!wt::LimitTintRgba(c, out), "finite tint returns unchanged");
        for (int i = 0; i < 4; ++i) {
            Check(Bits(out[i]) == Bits(c[i]), "finite tint preserved bit-for-bit");
        }
    }
}

void CheckNonFiniteRgbReplaced() {
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // All-NaN RGB becomes kNonFiniteRgbFallback (-1024.0f) with finite alpha bit-exact.
    {
        const float c[4] = {nan, nan, nan, 0.372f};
        float out[4];
        Check(wt::LimitTintRgba(c, out), "NaN RGB triggers replacement");
        Check(out[0] == -1024.0f && out[1] == -1024.0f && out[2] == -1024.0f &&
                  Bits(out[3]) == Bits(0.372f),
              "NaN RGB maps to -1024.0f with alpha preserved");
    }

    // +Inf and -Inf RGB also map to kNonFiniteRgbFallback.
    {
        const float c_pos[4] = {inf, inf, inf, 0.85f};
        const float c_neg[4] = {-inf, -inf, -inf, 0.85f};
        float out[4];
        Check(wt::LimitTintRgba(c_pos, out), "+Inf RGB triggers replacement");
        Check(out[0] == -1024.0f && out[1] == -1024.0f && out[2] == -1024.0f &&
                  Bits(out[3]) == Bits(0.85f),
              "+Inf RGB maps to -1024.0f");
        Check(wt::LimitTintRgba(c_neg, out), "-Inf RGB triggers replacement");
        Check(out[0] == -1024.0f && out[1] == -1024.0f && out[2] == -1024.0f &&
                  Bits(out[3]) == Bits(0.85f),
              "-Inf RGB maps to -1024.0f");
    }

    // Mixed finite + non-finite RGB: only non-finite channel replaced; finite
    // negative/large channels stay bit-for-bit untouched.
    {
        const float c[4] = {nan, -5.0f, 100.0f, -2.5f};
        float out[4];
        Check(wt::LimitTintRgba(c, out), "mixed non-finite RGB triggers replacement");
        Check(out[0] == -1024.0f && Bits(out[1]) == Bits(-5.0f) &&
                  Bits(out[2]) == Bits(100.0f) && Bits(out[3]) == Bits(-2.5f),
              "only non-finite RGB channel replaced; finite siblings preserved bit-for-bit");
    }
}

void CheckNonFiniteAlphaReplaced() {
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();

    const float bad_alphas[] = {nan, inf, -inf};
    for (float a : bad_alphas) {
        const float c[4] = {-5.0f, 6.0f, 0.25f, a};
        float out[4];
        Check(wt::LimitTintRgba(c, out), "non-finite alpha triggers replacement");
        Check(Bits(out[0]) == Bits(-5.0f) && Bits(out[1]) == Bits(6.0f) &&
                  Bits(out[2]) == Bits(0.25f) && out[3] == -1.0f,
              "non-finite alpha maps to -1.0f with finite RGB preserved bit-for-bit");
    }
}

void CheckTintArray() {
    constexpr uint32_t kAddr = 0x40010000u;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    // All 9 finite slots (including chrome negatives and large values): zero guest writes.
    {
        FakeMem mem;
        for (uint32_t s = 0; s < wt::kTintSlotCount; ++s) {
            mem.f32_bits[kAddr + s * wt::kTintStride + 0u] = Bits(-5.0f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 4u] = Bits(-5.0f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 8u] = Bits(100.0f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 12u] = Bits(5.0f);
        }
        wt::ApplyTintArrayLimit(mem, kAddr);
        Check(mem.writes == 0, "finite 9-slot array performs zero guest writes");
    }

    // Mix of NaN/Inf window slots (0..3, 8) and finite chrome lamp slots (4..7).
    {
        FakeMem mem;
        for (uint32_t s = 0; s < wt::kTintSlotCount; ++s) {
            const bool is_win = (s <= 3u || s == 8u);
            mem.f32_bits[kAddr + s * wt::kTintStride + 0u] = Bits(is_win ? nan : -2.0f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 4u] = Bits(is_win ? -1.0e18f : 6.0f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 8u] = Bits(is_win ? inf : -2.0f);
            mem.f32_bits[kAddr + s * wt::kTintStride + 12u] = Bits(is_win ? 0.372f : 0.9f);
        }
        wt::ApplyTintArrayLimit(mem, kAddr);
        Check(mem.writes == 5 * 4, "only the 5 non-finite slots are rewritten");
        for (uint32_t s = 0; s < wt::kTintSlotCount; ++s) {
            const uint32_t b = kAddr + s * wt::kTintStride;
            if (s <= 3u || s == 8u) {
                Check(mem.F32(b) == wt::kNonFiniteRgbFallback &&
                          mem.F32Bits(b + 4u) == Bits(-1.0e18f) &&
                          mem.F32(b + 8u) == wt::kNonFiniteRgbFallback &&
                          mem.F32Bits(b + 12u) == Bits(0.372f),
                      "non-finite slot " + std::to_string(s) + " sanitized with finite channels kept");
            } else {
                Check(mem.F32Bits(b) == Bits(-2.0f) && mem.F32Bits(b + 4u) == Bits(6.0f) &&
                          mem.F32Bits(b + 8u) == Bits(-2.0f) && mem.F32Bits(b + 12u) == Bits(0.9f),
                      "finite chrome lamp slot " + std::to_string(s) + " untouched");
            }
        }
    }
}

}  // namespace

int main() {
    CheckFinitePassThrough();
    CheckNonFiniteRgbReplaced();
    CheckNonFiniteAlphaReplaced();
    CheckTintArray();
    std::printf("window_tint_limit_test: %d check(s), %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

// Limits impossible neon colour/intensity values where the game builds its
// neon lights and glow volumes (neon_limit.h holds the pure rules and offsets).
// Registered as midasm hooks in larecomp_config.toml.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>

#include <cstdint>

#include "hooks_internal.h"
#include "neon_limit.h"
#include "settings/larecomp_settings.h"

namespace {

struct GuestMem {
    uint8_t* base;
    uint32_t U32(uint32_t addr) const { return ReadGuestU32(base, addr); }
    float F32(uint32_t addr) const { return ReadGuestF32(base, addr); }
    void WriteF32(uint32_t addr, float v) const { WriteGuestF32(base, addr, v); }
};

uint8_t* GuestBase() {
    auto* runtime = REX_RUNTIME();
    return runtime ? runtime->GetMembase().GetBase() : nullptr;
}

thread_local float g_ext_neon_fade = 0.0f;

mcla::neon_limit::NeonRules CurrentRules() {
    mcla::neon_limit::NeonRules rules;
    rules.limit_off = larecomp::settings::mcla_fix_neon_limit_off.Get();
    rules.legacy = larecomp::settings::mcla_fix_neon_legacy.Get();
    return rules;
}

}  // namespace

// sub_823CFCE0 at 0x823D0078, right before SetVar for neonLightColor_Falloff.
void Hook_DriverNeonLimit(PPCRegister& out_vec4, PPCRegister& cfg, PPCRegister& record) {
    uint8_t* base = GuestBase();
    if (!base) return;
    GuestMem mem{base};
    const auto rules = CurrentRules();
    mcla::neon_limit::ApplyDriverNeonLimit(mem, out_vec4.u32, cfg.u32, record.u32, rules);
}

// sub_823553F8 at 0x82355BB8, capturing the computed day/night fade in f0.
void Hook_ExtNeonFadeCapture(PPCRegister& fade) {
    g_ext_neon_fade = static_cast<float>(fade.f64);
}

// sub_823553F8 at 0x82356084, before submitting the exterior light (+560) and
// bounce tubes (+568) to the light manager.
void Hook_ExtNeonLimit(PPCRegister& self, PPCRegister& enabled) {
    uint8_t* base = GuestBase();
    if (!base) return;
    GuestMem mem{base};
    const auto rules = CurrentRules();
    mcla::neon_limit::ApplyExteriorNeonLimit(mem, self.u32, enabled.u32, g_ext_neon_fade, rules);
}

// sub_823523C0 at 0x823527EC, after updating exterior (+2656/+2680) and
// interior (+2960/+2984) glow volumes.
void Hook_GlowVolumeNeonLimit(PPCRegister& self, PPCRegister& cust) {
    uint8_t* base = GuestBase();
    if (!base) return;
    GuestMem mem{base};
    const auto rules = CurrentRules();
    mcla::neon_limit::ApplyGlowVolumeNeonLimit(mem, self.u32, cust.u32, rules);
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>

void Hook_DriverNeonLimit(PPCRegister&, PPCRegister&, PPCRegister&) {}
void Hook_ExtNeonFadeCapture(PPCRegister&) {}
void Hook_ExtNeonLimit(PPCRegister&, PPCRegister&) {}
void Hook_GlowVolumeNeonLimit(PPCRegister&, PPCRegister&) {}
#endif  // REXGLUE_HAS_XEO3_TARGET

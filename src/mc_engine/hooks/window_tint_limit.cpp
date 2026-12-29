// Sanitizes TintColors and BumpedTintColors right before shader constant upload
// in sub_82357DC0 (window_tint_limit.h holds the pure rules).
// Registered as midasm hooks in larecomp_config.toml.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>

#include <cstdint>

#include "hooks_internal.h"
#include "window_tint_limit.h"

namespace {

struct GuestMem {
    uint8_t* base;
    float F32(uint32_t addr) const { return ReadGuestF32(base, addr); }
    void WriteF32(uint32_t addr, float v) const { WriteGuestF32(base, addr, v); }
};

uint8_t* GuestBase() {
    auto* runtime = REX_RUNTIME();
    return runtime ? runtime->GetMembase().GetBase() : nullptr;
}

}  // namespace

// sub_82357DC0 at 0x823580A8 (TintColors) and 0x823580B4 (BumpedTintColors):
// r4 points to the 9-element vec4 array on the guest stack.
void Hook_TintColorsLimit(PPCRegister& tint_array) {
    uint8_t* base = GuestBase();
    if (!base) return;
    GuestMem mem{base};
    mcla::window_tint_limit::ApplyTintArrayLimit(mem, tint_array.u32);
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>

void Hook_TintColorsLimit(PPCRegister&) {}
#endif  // REXGLUE_HAS_XEO3_TARGET

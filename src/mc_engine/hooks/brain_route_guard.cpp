#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// The guard of a cruising driver's route (brain_route_guard.h).
// ===========================================================================

#include <atomic>
#include <cstdint>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "guest_words.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/brain_route_guard.h"

REX_EXTERN(__imp__rex_sub_82745DC8);  // a cruising driver hears from its route

namespace {

struct GuestMem {
    uint8_t* base;
    uint32_t Read32(uint32_t address) const { return larecomp::be::Load<uint32_t>(base + address); }
    void Write32(uint32_t address, uint32_t value) { larecomp::be::Store<uint32_t>(base + address, value); }
};

std::atomic<bool> g_reported = false;

}  // namespace

extern "C" REX_FUNC(rex_sub_82745DC8) {
    const uint32_t brain = ctx.r3.u32;
    __imp__rex_sub_82745DC8(ctx, base);
    GuestMem mem{base};
    if (mcla::hooks::brain_route::Repair(mem, brain) && !g_reported.exchange(true)) {
        MC_WARN("[brain-route] the driver at {:08X} reached the end of its route and found no lane to go on from; it was left following "
                "no route, which closes the game, and is now treated as having no lane (logged once)",
                brain);
    }
}
#endif  // REXGLUE_HAS_XEO3_TARGET

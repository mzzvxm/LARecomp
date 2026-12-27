// The player's own car never keeps the roof the game gives other players' cars
// (own_hardtop_rules.h).
//
// Every copy of a CarConfig goes through sub_8238EE58 (sub_8238EFE0 jumps to
// it): garage slot to car loader when a car is loaded, and back when it is
// saved. A copy that lands in one of the player's own configs loses the roof, so
// it is not built with it and it is not written into the garage. A save that
// already holds it is cleared when it is read.
#include "own_hardtop.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_log.h"
#include "mc_engine/hooks/owned_cars.h"
#include "own_hardtop_rules.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_8238EE58);  // CarConfig copy: r3 = to, r4 = from

namespace larecomp::own_hardtop {
namespace {

void Check(uint8_t* base, uint32_t config, const char* where) {
    if (!larecomp::settings::online_hardtop_repair.Get()) return;
    if (!Remove(base, config, owned_cars::Cap(), [](uint32_t slot) { return owned_cars::CarAddress(slot); })) return;
    LARECOMP_APP_INFO("[car] took the hardtop kept from online off the player's own {} ({})", ModelOf(base, config), where);
}

}  // namespace

void AfterSaveLoad(unsigned char* base) {
    if (!base) return;
    const uint32_t slots = owned_cars::Cap();
    for (uint32_t i = 0; i < slots; ++i) Check(base, owned_cars::CarAddress(i), "save read");
}

}  // namespace larecomp::own_hardtop

extern "C" REX_FUNC(rex_sub_8238EE58) {
    const uint32_t to = ctx.r3.u32;
    __imp__rex_sub_8238EE58(ctx, base);
    larecomp::own_hardtop::Check(base, to, "car copied");
}

#else  // REXGLUE_HAS_XEO3_TARGET

namespace larecomp::own_hardtop {
void AfterSaveLoad(unsigned char*) {}
}  // namespace larecomp::own_hardtop

#endif  // REXGLUE_HAS_XEO3_TARGET

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_log.h"
#include "mc_engine/hooks/local_races.h"

REX_EXTERN(__imp__rex_sub_8273F918);

// mcRaceArray_LocalHookmanFilter. Leave the game's ordering and history
// intact so Next Race can still pick the least recent race on a short list.
extern "C" REX_FUNC(rex_sub_8273F918) {
    const uint32_t array = ctx.r3.u32;
    __imp__rex_sub_8273F918(ctx, base);
    uint8_t* list = base + array;
    const uint32_t entries = (uint32_t(list[0]) << 24) | (uint32_t(list[1]) << 16) |
                             (uint32_t(list[2]) << 8) | list[3];
    const auto removed = mc::local_races::TrimEmptyTail(list, base + entries);
    if (removed) {
        LARECOMP_APP_INFO("[local-races] skipped {} empty slots before Next Race", removed);
    }
}
#endif

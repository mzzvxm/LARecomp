// The vinyl layer list's refresh (sub_826A2268) asks for the empty row's
// picture in a slot that can be anywhere (vinyl_blank_row.h). Correct the slot
// on the way into the picture loader, for that one call.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <cstdint>

#include "hooks_internal.h"
#include "vinyl_blank_row.h"

namespace {
constexpr uint32_t kBlankRowReturn = 0x826A2344;  // after the refresh's call for the empty row
constexpr uint32_t kGaragePtr = 0x82908D64;
constexpr uint32_t kGarageLayers = 57772;  // used layers of the surface being edited
}  // namespace

REX_EXTERN(__imp__rex_sub_82213B80);  // load a picture into a slot: (manager, slot, name)
extern "C" REX_FUNC(rex_sub_82213B80) {
    if (uint32_t(ctx.lr) == kBlankRowReturn) {
        const uint32_t garage = ReadGuestU32(base, kGaragePtr);
        const int layers = int(ReadGuestU32(base, garage + kGarageLayers));
        const int slot = larecomp::vinyl::BlankRowSlot(layers, ctx.r4.s32);
        if (slot < 0) return;
        ctx.r4.s64 = slot;
    }
    __imp__rex_sub_82213B80(ctx, base);
}
#endif

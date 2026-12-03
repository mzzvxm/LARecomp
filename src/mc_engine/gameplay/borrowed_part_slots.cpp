#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <cstdint>

#include "mc_engine/gameplay/borrowed_part_slots.h"

REX_EXTERN(__imp__rex_sub_82371678);
REX_EXTERN(__imp__rex_sub_82371A38);
REX_EXTERN(__imp__rex_sub_82360D88);
REX_EXTERN(__imp__rex_sub_82360D98);
REX_EXTERN(__imp__rex_sub_82360DF8);
REX_EXTERN(__imp__rex_sub_82360E68);

namespace {

void LendSlot(PPCContext& ctx) {
    const auto part = larecomp::borrowed_parts::Resolve(ctx.r4.u32, ctx.r5.u32);
    if (part.slot == ctx.r4.u32 && part.variant == ctx.r5.u32) return;
    ctx.r4.u64 = part.slot;
    ctx.r5.u64 = part.variant;
}

}  // namespace

extern "C" REX_FUNC(rex_sub_82371678) {
    LendSlot(ctx);
    __imp__rex_sub_82371678(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82371A38) {
    LendSlot(ctx);
    __imp__rex_sub_82371A38(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82360D88) {
    LendSlot(ctx);
    __imp__rex_sub_82360D88(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82360D98) {
    LendSlot(ctx);
    __imp__rex_sub_82360D98(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82360DF8) {
    LendSlot(ctx);
    __imp__rex_sub_82360DF8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82360E68) {
    LendSlot(ctx);
    __imp__rex_sub_82360E68(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET

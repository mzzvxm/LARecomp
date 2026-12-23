#ifndef REXGLUE_HAS_XEO3_TARGET
// A car takes its animated parts only from the slots it holds.
//
// All cars of one model share one part table, with a use count per part. A car
// without an interior (gfx type +41 = 0) holds slots 0..43 only; the interior,
// 44..54, belongs to the cars that have one (sub_8235C410, sub_82353700).
//
// sub_823613C8 finds a named part ("tach_upgrade", ...) for the car's
// animations and always searched all 55 slots. In a session of more than 8
// slots the other players' cars have no interior (sub_82276528), so the search
// gave them the gauges of the local player's car when it was the same model.
// The car kept the pointer; when the local player changed car the gauges were
// unloaded, and the next update of the other car read freed memory
// (sub_8233E790, the tach_upgrade block).
#include <cstdint>
#include <cstring>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

REX_EXTERN(__imp__rex_sub_823613C8);
REX_EXTERN(rex_sub_823DB730);  // string compare, case ignored
REX_EXTERN(rex_sub_82371868);  // (table, lod) the body's drawable
REX_EXTERN(rex_sub_82371A38);  // (table, slot, variant, lod) a part's drawable
REX_EXTERN(rex_sub_823233D0);  // (drawable, name) its entry with that name

namespace {

constexpr uint32_t kExteriorSlots = 44;
constexpr uint32_t kSkinnedTopName = 0x82046A10;  // "skinned_top"
constexpr uint32_t kFrameSize = 128;

uint32_t Load8(const uint8_t* base, uint32_t ea) { return base[ea]; }

uint32_t Load32(const uint8_t* base, uint32_t ea) {
    uint32_t v;
    std::memcpy(&v, base + ea, sizeof(v));
    return __builtin_bswap32(v);
}

void Store32(uint8_t* base, uint32_t ea, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(base + ea, &v, sizeof(v));
}

}  // namespace

// r3 = car gfx type, r4 = name, r5 = car config; returns the entry or 0.
extern "C" REX_FUNC(rex_sub_823613C8) {
    const uint32_t gfx = ctx.r3.u32;
    const bool has_interior = Load8(base, gfx + 41) != 0;
    if (has_interior) {
        __imp__rex_sub_823613C8(ctx, base);
        return;
    }

    const uint32_t name = ctx.r4.u32;
    const uint32_t variants = ctx.r5.u32 + 2144;
    const auto saved_r1 = ctx.r1;
    const auto saved_lr = ctx.lr;
    ctx.r1.u64 = saved_r1.u32 - kFrameSize;
    Store32(base, ctx.r1.u32, saved_r1.u32);

    ctx.r3.u64 = kSkinnedTopName;
    rex_sub_823DB730(ctx, base);
    const bool full_detail = ctx.r3.s32 == 0 && Load8(base, gfx + 40) != 0;
    const uint32_t lod = full_detail ? 0 : 1;

    const auto find_in = [&](uint32_t drawable) -> uint32_t {
        if (drawable == 0) return 0;
        ctx.r3.u64 = drawable;
        ctx.r4.u64 = name;
        rex_sub_823233D0(ctx, base);
        return ctx.r3.u32;
    };

    ctx.r3.u64 = Load32(base, gfx + 32);
    ctx.r4.u64 = lod;
    rex_sub_82371868(ctx, base);
    uint32_t found = find_in(ctx.r3.u32);
    for (uint32_t slot = 0; found == 0 && slot < kExteriorSlots; ++slot) {
        ctx.r3.u64 = Load32(base, gfx + 32);
        ctx.r4.u64 = slot;
        ctx.r5.u64 = Load8(base, variants + slot);
        ctx.r6.u64 = lod;
        rex_sub_82371A38(ctx, base);
        found = find_in(ctx.r3.u32);
    }

    ctx.r1 = saved_r1;
    ctx.lr = saved_lr;
    ctx.r3.u64 = found;
}

#endif  // REXGLUE_HAS_XEO3_TARGET

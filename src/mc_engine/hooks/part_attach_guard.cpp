// A car's part whose instance was never made is answered "no" instead of being read (see part_attach_guard.h).
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <map>
#include <mutex>

#include "larecomp_log.h"
#include "mc_engine/hooks/part_attach_guard.h"

REX_EXTERN(__imp__rex_sub_82357600);
REX_EXTERN(__imp__rex_sub_8235CBD0);
REX_EXTERN(__imp__rex_sub_82360F88);

namespace {

// The car whose parts are being attached on this thread, 0 outside an attach.
thread_local uint32_t t_attaching = 0;
// That attach met a part with no instance.
thread_local bool t_mismatch = false;

std::mutex g_mutex;
std::map<uint32_t, int> g_redone;  // by car address

uint32_t U8(const uint8_t* base, uint32_t address) {
    return base[address];
}

uint32_t U32(const uint8_t* base, uint32_t address) {
    const uint8_t* p = base + address;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

}  // namespace

extern "C" REX_FUNC(rex_sub_8235CBD0) {
    const uint32_t car = ctx.r3.u32, outer = t_attaching;
    const bool outer_mismatch = t_mismatch, pending = base[car + 6467] != 0;
    t_attaching = car;
    t_mismatch = false;
    __imp__rex_sub_8235CBD0(ctx, base);
    if (larecomp::part_attach::StartsCountAgain(pending, pending && base[car + 6467] != 0, t_mismatch)) {
        std::lock_guard lock(g_mutex);
        g_redone.erase(car);
    }
    t_attaching = outer;
    t_mismatch = outer_mismatch || t_mismatch;
}

extern "C" REX_FUNC(rex_sub_82357600) {
    namespace pa = larecomp::part_attach;
    const uint32_t car = ctx.r3.u32, slot = ctx.r5.u32, r7 = ctx.r7.u32;
    if (slot >= pa::kSlots || U32(base, pa::InstanceAt(car, slot, r7)) != 0) {
        __imp__rex_sub_82357600(ctx, base);
        return;
    }

    // What the game itself is about to ask.
    const uint32_t config = U32(base, car + 20);
    const uint32_t model = U32(base, config + 80);
    const uint32_t variant = U8(base, U32(base, config + 132) + 2144 + slot);
    const PPCContext saved = ctx;
    ctx.r3.u64 = model;
    ctx.r4.u64 = slot;
    ctx.r5.u64 = variant;
    ctx.r6.u64 = U8(base, model + 40) == 0 ? 1 : 0;
    __imp__rex_sub_82360F88(ctx, base);
    const uint32_t part = ctx.r3.u32;
    ctx = saved;
    ctx.r3.u64 = 0;

    if (part != 0) t_mismatch = true;

    pa::Missing missing;
    {
        std::lock_guard lock(g_mutex);
        const auto found = g_redone.find(car);
        const int earlier = found == g_redone.end() ? 0 : found->second;
        missing = pa::OnMissingInstance(part != 0, earlier);
        if (missing.redo) g_redone[car] = earlier + 1;
    }
    if (missing.report) {
        LARECOMP_APP_WARN(
            "[part-attach] car {:08X} slot {} variant {} has no instance but sub_82360F88 gives {:08X}; attaching car {:08X}, "
            "its attach pending {}, its parts counted ready {}: left out, attach asked again",
            car, slot, variant, part, t_attaching, U8(base, car + 6467), U8(base, car + 6487));
    }
    // What sub_82351FC0 does: the attach runs again at the car's next update and makes the instance.
    if (missing.redo) base[car + 6467] = 1;
}

#endif  // REXGLUE_HAS_XEO3_TARGET

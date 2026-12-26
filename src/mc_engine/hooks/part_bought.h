#pragma once
//
// The answer to "is this part bought" (sub_823901C0, hooked in part_menu.cpp). Apart from the hook so that
// guest_call_test.cpp can run it without the game.
//
#include <cstdint>

#include "larecomp_guest.h"
#include "mc_engine/modloader/mod_rules.h"

namespace part_menu {

// The registers hold the car's record (r3), the category (r4) and the variant (r5). `bits_of` gives the number
// of purchase bits of the category, `game_test` is the game's own test, run for a variant that has a bit.
inline void AnswerBought(::PPCContext& ctx, uint8_t* base, ::PPCFunc* bits_of, ::PPCFunc* game_test) {
    const int32_t bits = larecomp::guest::Call<int32_t>(bits_of, ctx.r3.u32, ctx.r4.u32);
    if (!mc::modloader::rules::HasPurchaseBit(ctx.r5.s32, bits)) {
        ctx.r3.u64 = 0;
        return;
    }
    game_test(ctx, base);
}

}  // namespace part_menu

// The "24/31" of a race.
//
// The HUD movie (hud.xsf) has two layouts for it, picked by the total each frame: up to 9
// and more than 9, where the whole counter goes 20 to the left and the total 13 back to
// the "/". That 13 is made for totals that start with the narrow 1 (10 to 16); a 2 or a 3
// is wider and runs into the "/".
//
// The race's script hands the movie the total with FlashHelper_SetGlobalInt(movie,
// "PosMax", total). Here the two numbers of the second layout, constants of the movie's
// bytecode, are set for that total: the counter goes further left by what the total goes
// right, so its right edge stays where it was.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <cstring>

#include "larecomp_guest.h"
#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_82721408);

namespace {

constexpr uint32_t kMovieContext = 56, kContextFile = 28;
constexpr uint32_t kCounterX = 0x11E9E, kTotalX = 0x11EC1;  // of the movie's file: int32, little endian
constexpr int32_t kGameCounterX = -20, kGameTotalX = -13;
constexpr int32_t kWider = 13;  // how much more room a total from 20 on needs

// Push <register or name>, <int32>; SetMember. The byte before the constant is its type.
constexpr uint8_t kPushInt = 0x07, kSetMember = 0x4F;

uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, larecomp::guest::Membase() + a, 4);
    return __builtin_bswap32(v);
}

// The constant at `at`, if it is still one of the two this file knows.
bool Known(uint32_t at, int32_t game, int32_t wide) {
    const uint8_t* b = larecomp::guest::Membase() + at;
    int32_t v;
    std::memcpy(&v, b, 4);
    return b[-1] == kPushInt && b[4] == kSetMember && (v == game || v == wide);
}

void Set(uint32_t at, int32_t v) { std::memcpy(larecomp::guest::Membase() + at, &v, 4); }

}  // namespace

// FlashHelper_SetGlobalInt(movie, name, value); a script native: r3 -> +8 arguments.
extern "C" REX_FUNC(rex_sub_82721408) {
    const uint32_t args = Rd32(ctx.r3.u32 + 8);
    const uint32_t movie = Rd32(args), name = Rd32(args + 4);
    const int32_t value = int32_t(Rd32(args + 8));
    if (movie && name && std::strcmp(reinterpret_cast<const char*>(base + name), "PosMax") == 0) {
        const uint32_t context = Rd32(movie + kMovieContext);
        const uint32_t file = context ? Rd32(context + kContextFile) : 0;
        const int32_t wider = value >= 20 ? kWider : 0;
        if (file && Known(file + kCounterX, kGameCounterX, kGameCounterX - kWider) &&
            Known(file + kTotalX, kGameTotalX, kGameTotalX + kWider)) {
            Set(file + kCounterX, kGameCounterX - wider);
            Set(file + kTotalX, kGameTotalX + wider);
        } else {
            LARECOMP_APP_INFO("[race-hud] total {}: the counter's layout is not in this movie", value);
        }
    }
    __imp__rex_sub_82721408(ctx, base);
}
#endif

// Log lines for a car left in a broken state (damaged out for good, no interior, no slipstream).
// The game reports none of what follows. Nothing here changes what it does.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <cstdint>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "hooks_internal.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "state_watch.h"

REX_EXTERN(__imp__rex_sub_82554590);  // scrThread::Abort(thread, reason)
REX_EXTERN(rex_sub_825544A0);         // the thread's script name
REX_EXTERN(__imp__rex_sub_822CADF0);  // builds the car of a slot

namespace {
constexpr uint32_t kThreadPc = 16;
mc::state_watch::Change g_damaged_out(false);  // the game thread's
}  // namespace

// A car that stays damaged out shows as a "began" with no "ended" after it.
void mc::state_watch::PollLocalCar(const uint8_t* base, uint32_t r13) {
    const uint32_t block = r13 ? ReadGuestU32(base, r13) : 0;
    const std::optional<bool> out = LocalCarDamagedOut(
        [base](uint32_t address) { return ReadGuestU32(base, address); },
        block != 0 && base[block + 72] != 0);
    if (out && g_damaged_out.To(*out)) {
        LARECOMP_APP_INFO("[damage-out] {}", *out ? "began" : "ended");
    }
}

// A script that hits an error is stopped for the rest of the run, and whatever it was in the middle
// of stays as it was. The game's own message goes to a print function that does nothing.
extern "C" REX_FUNC(rex_sub_82554590) {
    const uint32_t thread = ctx.r3.u32;
    const uint32_t reason = ctx.r4.u32;
    // Asking for the name runs game code: the whole context goes back, so the game's own stop
    // starts from what its caller left.
    const PPCContext saved = ctx;
    rex_sub_825544A0(ctx, base);
    const uint32_t name = ctx.r3.u32;
    ctx = saved;
    LARECOMP_APP_ERROR("[script] the game stopped script '{}' at {}: {}",
                       mc::state_watch::GuestText(base, name),
                       ReadGuestU32(base, thread + kThreadPc),
                       mc::state_watch::GuestText(base, reason));
    __imp__rex_sub_82554590(ctx, base);
}

// r4 = the slot (0 = the local player), r9 = build the car without an interior. The local player's
// car should never be built that way.
extern "C" REX_FUNC(rex_sub_822CADF0) {
    if (ctx.r4.s32 == 0 && (ctx.r9.u32 & 0xFF) != 0) {
        LARECOMP_APP_ERROR("[car] the local player's car is being built without an interior (caller {:08X})",
                           static_cast<uint32_t>(ctx.lr));
    }
    __imp__rex_sub_822CADF0(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET

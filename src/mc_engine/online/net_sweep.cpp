// A player-count limit in the post-race standings that stays at 16 when the
// session allows more players.
//
// Post-race standings (StandingsForm, sub_82674FF8): a local finishing
// position above 16 is shown as RACE_RESULT_DNF (cmpwi r25,16 ; bgt
// @0x826750C4/0x826750CC). Positions up to the session limit take the "%d" +
// suffix path instead; the 4-byte buffer at form+1004 holds "31".
//
// With net_max_players left at 16 the hook is a no-op.

#include "max_players.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include "larecomp_guest.h"

#include <cstdint>

namespace {
constexpr int kGameRows = 16;
}  // namespace

// 0x826750CC (before bgt) in sub_82674FF8: r25 = local finishing position.
// Returning true skips the branch to the DNF text, so 17..N print as numbers.
// r25 itself is left alone: it is the value printed and the suffix selector.
bool NetSweep_826750CC(PPCRegister& r25) {
    if (!net_limits::MaxPlayersChanged()) return false;
    return r25.s32 > kGameRows && r25.s32 <= net_limits::MaxPlayers();
}

#else
#include <rex/ppc/context.h>
bool NetSweep_826750CC(PPCRegister&) { return false; }
#endif

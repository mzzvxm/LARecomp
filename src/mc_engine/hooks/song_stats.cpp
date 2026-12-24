// Songs do not take room in the player's saved stats.
//
// The game keeps every stat of the player (career counters, race records, distance
// per car, achievements, "this tutorial was shown") in one sorted list with room for
// 1000 entries: sub_822D1CA8 refuses a new entry past that, and nobody is told. Each
// time the HUD announces a song, sub_82208930 adds one to the stat 'tMTP' of that
// song, so every different song that plays takes an entry for good. The game's own
// radio has too few songs for that to matter. With custom music there can be well over
// a thousand, and a player's save had 866 of its 1000 entries taken by songs.
//
// Once the list is full, no new stat can be recorded. The racers of tournaments show
// it best: their script stores 'tTTO' = 1 and shows the tutorial while 'tTTO' reads 0,
// and it drops the headlight flash of that pass. With no room for 'tTTO' the tutorial
// comes back forever and the tournament cannot be entered.
//
// The per-song count is only ever written: no other code of the game and none of its
// scripts asks for it by name. So it is not recorded any more. The total over all songs
// ('tMTC', one entry) stays.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <cstdint>

#include "hooks_internal.h"
#include "song_stats.h"

REX_EXTERN(__imp__rex_sub_822D1D88);  // mcStatsManagerGame: apply one stat change (r4)

namespace song_stats = larecomp::song_stats;

// A stat change starts with the tag it is for. The answer 0 is the game's own for a
// change it does not take.
extern "C" REX_FUNC(rex_sub_822D1D88) {
    const uint32_t change = ctx.r4.u32;
    if (change && ReadGuestU32(base, change) == song_stats::kSongTag) {
        ctx.r3.u64 = 0;
        return;
    }
    __imp__rex_sub_822D1D88(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET

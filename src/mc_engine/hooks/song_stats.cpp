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
// scripts asks for it by name. So it is not recorded any more, and the entries a save
// already has are taken out when it is loaded, which makes room in a full list. The
// total over all songs ('tMTC', one entry) stays.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include <rex/memory/mapped_ptr.h>

#include <cstdint>

#include "hooks_internal.h"
#include "larecomp_log.h"
#include "song_stats.h"

REX_EXTERN(__imp__rex_sub_822D1D88);  // mcStatsManagerGame: apply one stat change (r4)
REX_EXTERN(__imp__rex_sub_822D1A78);  // mcStatsManagerGame: load from the save buffer (r4, room r5)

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

// The song entries go out of the buffer before the game reads it. The file is not
// touched here: the next save of the game writes the shorter list.
extern "C" REX_FUNC(rex_sub_822D1A78) {
    const uint32_t buffer = ctx.r4.u32;
    const uint32_t room = ctx.r5.u32;
    if (buffer) {
        // The buffer may be physical memory, which a Mac keeps 4 KB further on
        // than base + address.
        uint8_t* const data = rex::memory::GuestPtr(base, buffer);
        const uint32_t dropped = song_stats::DropSongEntries(data, room);
        if (dropped) {
            const uint32_t left = ReadGuestU32(data, song_stats::kCountOffset);
            LARECOMP_APP_INFO("[song-stats] {} song entries taken out of the save's stats: {} of {} in use, was {}",
                              dropped, left, song_stats::kMaxEntries, left + dropped);
        }
    }
    __imp__rex_sub_822D1A78(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET

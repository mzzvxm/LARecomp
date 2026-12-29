// Players who join a room while racers who left still hold their places.
//
// How the game does it:
//   A racer who leaves during a race keeps its entry in the room, its gamer object and its connection slot until the
//   race is over (net_places.h). The host counts the members only (sub_824889B8 @0x82488B20..B70), so it lets a new
//   player in although no table has room. sub_82297B68 then creates the gamer object first (sub_82271118), gets no
//   slot for it (sub_822995E0 returns 0, nobody looks) and no entry, and gives up, leaving the object behind. When
//   that player leaves, the object is found, sub_8227CEF0 asks for its slot and reads +0xD4 of the null it gets back
//   (@0x8227D0BC). Every machine of the room holds the same tables, so the whole room crashes. With the 31 gamer
//   objects taken as well, sub_82271118 reads address 0x10 as soon as the player arrives.
//   The game's own room of 16 has the same tables (31 places), so it never ran out.
//
// Here:
//   - the host counts the places that are really free, and answers "the room is full" the way the game does;
//   - a member there is no place for (the host is an older version, or became the host during the race and never knew
//     the racers who left) is not half added: it stays in the room's member list only, so nothing looks for a slot
//     when it leaves.
// All of it runs on the thread that updates the net manager.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <cstdint>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "net_places.h"

REX_EXTERN(__imp__rex_sub_82297B68);  // game session, event: a player was added to the room
REX_EXTERN(rex_sub_82297B68);         // replaced below; without C linkage the game would keep calling its own

namespace {

namespace places = larecomp::net_places;

constexpr uint32_t kNetGlobal = 0x8286D800;

// In the event sub_82485668 raises for a new member.
constexpr uint32_t kEventInfo = 16;

bool g_refused_logged = false;

}  // namespace

REX_FUNC(rex_sub_82297B68) {
    const uint32_t net = places::Load32(base, kNetGlobal);
    const uint64_t handle = places::Load64(base, ctx.r4.u32 + kEventInfo + places::kInfoHandle);
    if (net && !places::HasPlace(base, net, ctx.r3.u32, handle)) {
        LARECOMP_APP_WARN(
            "[online] a player joined while racers who left still hold their places: there is none for this one");
        ctx.r3.u64 = 0;
        return;
    }
    __imp__rex_sub_82297B68(ctx, base);
}

// 0x82488B94 in sub_824889B8: the member count left room for the player who asks. r30 = member list, the player's
// gamer info is at r1+744. True goes to the game's own "the room is full" answer at 0x82488B74.
bool NetPlaces_82488B94(PPCRegister& r30, const PPCRegister& r1) {
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return false;
    const uint32_t net = places::Load32(base, kNetGlobal);
    if (!net) return false;
    const uint32_t session = r30.u32 - places::kMembers;
    const uint64_t handle = places::Load64(base, r1.u32 + 744 + places::kInfoHandle);
    if (places::MayAdmit(base, net, session, handle)) {
        g_refused_logged = false;
        return false;
    }
    if (!g_refused_logged) {
        g_refused_logged = true;
        LARECOMP_APP_INFO("[online] room full: racers who left hold their places until the race is over");
    }
    return true;
}

#else
#include <rex/ppc/context.h>
bool NetPlaces_82488B94(PPCRegister&, const PPCRegister&) { return false; }
#endif

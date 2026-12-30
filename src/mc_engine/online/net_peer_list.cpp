// The per-peer send list of the net manager holds 30 records and refuses a 31st instead of writing past its block.
//
// How the game does it (IDB):
//   sub_8226E820 (net manager ctor) builds the list at 0x8226EA78 with assignment of 0xF to r4 at 0x8226EA74: sub_82298BB8
//   stores the count (u16 @+8) and the capacity (u16 @+10), and sub_822987C8 allocates 20 * capacity bytes and
//   fills each 20-byte record (id, state time, input time, distance, u16 flags, two bytes) with the "never sent"
//   values. The list is stored at manager+0x28.
//   sub_82298C20 (called once, from the gamer-added handler sub_8226D238 at 0x8226D2D4) looks the id up and, if it
//   is not there, appends at index `count` with no test against the capacity: the 16th remote gamer (the 17th
//   player) writes 20 bytes past the 300-byte block, and every later one writes 20 bytes further.
//   The other users only walk or shrink it: sub_82298CB0 (per frame, 0 .. count), sub_822989D8 (remove by id: swap
//   the last record in), sub_82298858 (count = 0), sub_82298848 (set owner, count = 0), the destructor sub_82298DD0
//   (frees the block when the capacity is not 0). Nothing else reads the capacity.
//
// The list is built for 30 records, one per remote slot of the 31-slot gamer table, whatever net_max_players says (a
// room can be opened by a host with a higher setting). The append is refused, once logged, when the list is full.
// Both hooks are always on; in a room of 16 or fewer players the list never gets past 15 records.

#include "net_peer_list.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include "larecomp_guest.h"

#include <atomic>
#include <cstdint>

#include "larecomp_log.h"

namespace {

std::atomic<bool> g_full_logged{false};

inline uint16_t Rd16(const uint8_t* b, uint32_t a) {
    return uint16_t((b[a] << 8) | b[a + 1]);
}

}  // namespace

// 0x8226EA74 (after assignment of 0xF to r4) in sub_8226E820: r4 = capacity passed to sub_82298BB8.
void NetPeerList_8226EA74(PPCRegister& r4) {
    r4.u64 = uint64_t(larecomp::net_peer_list::kCapacity);
}

// 0x82298C64 (before upper half assignment from flt_82003770@ha into r7; the halfword read from r3+8 into r11 before it is the target of the lookup's branches, so the hook sits one instruction
// later, where every path to the append has passed) in sub_82298C20: r3 = the list, the id is not in it yet. Returning true jumps to
// 0x82298CA8 (the return), so a full list is left as it is.
bool NetPeerList_82298C64(PPCRegister& r3) {
    const uint8_t* b = larecomp::guest::Membase();
    if (!b || r3.u32 == 0) return false;
    const uint32_t count = Rd16(b, r3.u32 + 8);
    const uint32_t capacity = Rd16(b, r3.u32 + 10);
    if (larecomp::net_peer_list::CanAppend(count, capacity)) return false;
    if (!g_full_logged.exchange(true, std::memory_order_relaxed))
        LARECOMP_APP_ERROR("[net-peers] send list is full ({} of {}); a remote player is not added to it", count, capacity);
    return true;
}

#else
#include <rex/ppc/context.h>
void NetPeerList_8226EA74(PPCRegister&) {}
bool NetPeerList_82298C64(PPCRegister&) { return false; }
#endif

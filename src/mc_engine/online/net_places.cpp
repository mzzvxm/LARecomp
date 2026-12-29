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
//     when it leaves;
//   - as soon as a place is free (the net manager gives them back right after the race), that member is added the way
//     the game adds one that just arrived.
// All of it runs on the thread that updates the net manager.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <cstdint>
#include <cstring>
#include <vector>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "net_places.h"

REX_EXTERN(__imp__rex_sub_82297B68);  // game session, event: a player was added to the room
REX_EXTERN(__imp__rex_sub_82272370);  // net manager update, once a frame
REX_EXTERN(rex_sub_82297B68);         // both replaced below; without C linkage the game would keep calling its own
REX_EXTERN(rex_sub_82272370);
REX_EXTERN(rex_sub_824F97C0);         // gamer info -> peer id
REX_EXTERN(rex_sub_82481B70);         // member list, peer id -> peer, 0 for none

namespace {

namespace places = larecomp::net_places;

constexpr uint32_t kNetGlobal = 0x8286D800;

// The event sub_82485668 raises for a new member.
constexpr uint32_t kEventInfo = 16;
constexpr uint32_t kEventJoinTime = 112;  // u64, copied from the peer
constexpr uint32_t kEventSlotType = 120;
constexpr uint32_t kEventData = 124;  // what the player sent with the request to join: address, size
constexpr uint32_t kEventDataSize = 128;
constexpr uint32_t kEventBytes = 144;
constexpr uint32_t kMaxJoinData = 512;
constexpr uint32_t kInfoBytes = 96;
constexpr uint32_t kMemberSlotType = 96;
constexpr uint32_t kPeerJoinTime = 56;

constexpr uint32_t kFrameEvent = 96;
constexpr uint32_t kFrameData = kFrameEvent + kEventBytes;
constexpr uint32_t kFrameSize = kFrameData + kMaxJoinData + 16;

// The join data of a member with no place: the game keeps it only while it handles the event.
struct JoinData {
    uint32_t session;
    uint64_t handle;
    std::vector<uint8_t> bytes;
};
std::vector<JoinData> g_join_data;

bool g_waiting = false;  // some member has no place yet
bool g_refused_logged = false;

void Store32(uint8_t* base, uint32_t ea, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(base + ea, &v, sizeof(v));
}

void KeepJoinData(const uint8_t* base, uint32_t session, uint64_t handle, uint32_t event) {
    std::erase_if(g_join_data, [&](const JoinData& d) { return d.session == session && d.handle == handle; });
    const uint32_t data = places::Load32(base, event + kEventData);
    const uint32_t size = places::Load32(base, event + kEventDataSize);
    if (data && size && size <= kMaxJoinData) g_join_data.push_back({session, handle, {base + data, base + data + size}});
}

// Adds a member that waited, from a frame of its own that holds the event.
void AddMember(PPCContext& ctx, uint8_t* base, uint32_t session, uint32_t member, uint64_t handle) {
    const uint64_t id = larecomp::guest::Call<uint64_t>(rex_sub_824F97C0, member);  // all 64 bits are compared
    const uint32_t peer = larecomp::guest::Call<uint32_t>(rex_sub_82481B70, session + places::kMembers, id);
    if (!peer) return;  // on its way out

    const PPCRegister r1 = ctx.r1;
    ctx.r1.u64 = r1.u32 - kFrameSize;
    Store32(base, ctx.r1.u32, r1.u32);
    const uint32_t event = ctx.r1.u32 + kFrameEvent;
    std::memset(base + event, 0, kEventBytes);
    Store32(base, event + 4, event);
    std::memcpy(base + event + kEventInfo, base + member, kInfoBytes);
    std::memcpy(base + event + kEventJoinTime, base + peer + kPeerJoinTime, 8);
    std::memcpy(base + event + kEventSlotType, base + member + kMemberSlotType, 4);
    for (const JoinData& d : g_join_data) {
        if (d.session != session || d.handle != handle) continue;
        const uint32_t data = ctx.r1.u32 + kFrameData;
        std::memcpy(base + data, d.bytes.data(), d.bytes.size());
        Store32(base, event + kEventData, data);
        Store32(base, event + kEventDataSize, uint32_t(d.bytes.size()));
        break;
    }
    larecomp::guest::Call<uint32_t>(__imp__rex_sub_82297B68, session, event);
    ctx.r1 = r1;
}

void PlaceWaiting(PPCContext& ctx, uint8_t* base) {
    const uint32_t net = places::Load32(base, kNetGlobal);
    g_waiting = false;
    if (!net) return;
    for (uint32_t s = 0; s < places::kSessions; ++s) {
        const uint32_t session = places::SessionAt(base, net, s);
        if (!session) return;
        // Adding a member does not change the member list, but the count is read again all the same.
        for (uint32_t i = 0; i < places::MemberCount(base, session); ++i) {
            const uint32_t member = places::MemberAt(base, session, i);
            if (!member) continue;
            const uint64_t handle = places::Load64(base, member + places::kInfoHandle);
            if (places::InRoom(base, session, handle)) continue;
            if (places::HasPlace(base, net, session, handle)) {
                AddMember(ctx, base, session, member, handle);
                if (places::InRoom(base, session, handle)) {
                    LARECOMP_APP_INFO("[online] a player who was waiting has a place in the room now");
                    continue;
                }
            }
            g_waiting = true;
        }
    }
    if (!g_waiting) g_join_data.clear();
}

}  // namespace

REX_FUNC(rex_sub_82297B68) {
    const uint32_t net = places::Load32(base, kNetGlobal);
    const uint64_t handle = places::Load64(base, ctx.r4.u32 + kEventInfo + places::kInfoHandle);
    if (net && !places::HasPlace(base, net, ctx.r3.u32, handle)) {
        g_waiting = true;
        KeepJoinData(base, ctx.r3.u32, handle, ctx.r4.u32);
        LARECOMP_APP_WARN(
            "[online] a player joined while racers who left still hold their places; added when the race is over");
        ctx.r3.u64 = 0;
        return;
    }
    __imp__rex_sub_82297B68(ctx, base);
}

REX_FUNC(rex_sub_82272370) {
    __imp__rex_sub_82272370(ctx, base);
    if (!g_waiting) return;
    PlaceWaiting(ctx, base);
    const uint32_t net = places::Load32(base, kNetGlobal);
    std::erase_if(g_join_data, [&](const JoinData& d) {
        return !net || !places::StillWaiting(base, net, d.session, d.handle);
    });
}

// 0x82488B94 in sub_824889B8: the member count left room for the player who asks. r30 = member list, the player's
// gamer info is at r1+744. True goes to the game's own "the room is full" answer at 0x82488B74.
bool NetPlaces_82488B94(PPCRegister& r30, const PPCRegister& r1) {
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return false;
    const uint32_t net = places::Load32(base, kNetGlobal);
    if (!net) return false;
    const uint32_t session = places::GameSession(base, net, r30.u32);
    if (!session) return false;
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

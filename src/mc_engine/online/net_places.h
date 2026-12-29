// Is there a place for one more player in the game's own online tables? Pure rules over guest memory, shared by the
// hooks in net_places.cpp and their test. `base` is the host base of the guest memory, `net` the guest address of the
// net manager (*0x8286D800).
//
// A player of a room takes three places on every machine:
//   - one of the 31 entries of the room (a game session, 4 of them at net+4288): gamer pointers from +12;
//   - for a remote player, one of the 31 gamer objects of the registry (net+4280: +8 array, +12 count, +14 capacity);
//   - for a remote player, one of the 30 remote connection slots (net+4296, +131152 + 220 * i, i = 1..30):
//     +196 the gamer, +208 bit 0x80 = free.
// A racer who leaves during a race keeps all three until the race is over (gamer+277, set by sub_82293770 when the
// race locks its racers and cleared by sub_822922B8), marked as gone by gamer+278. The room's member list (session+144,
// element pointers from +8180, count at +8308) loses the player at once, and that list is all the host used to count.
#pragma once

#include <cstdint>
#include <cstring>

namespace larecomp::net_places {

constexpr uint32_t kSessions = 4;
constexpr uint32_t kSessionBytes = 11824;
constexpr uint32_t kSessionEntries = 12;
constexpr uint32_t kEntries = 31;
constexpr uint32_t kMembers = 144;          // the room's member list inside a game session
constexpr uint32_t kMemberPointers = 8180;  // from the member list
constexpr uint32_t kMemberCount = 8308;
constexpr uint32_t kMaxMembers = 32;

constexpr uint32_t kNetRegistry = 4280;
constexpr uint32_t kNetLocalGamers = 4284;
constexpr uint32_t kNetSessions = 4288;
constexpr uint32_t kNetConnections = 4296;
constexpr uint32_t kLocalGamers = 4;
constexpr uint32_t kLocalGamerBytes = 10832;

constexpr uint32_t kSlots = 131152;
constexpr uint32_t kSlotBytes = 220;
constexpr uint32_t kSlotGamer = 196;
constexpr uint32_t kSlotFlags = 208;
constexpr uint32_t kSlotCount = 31;  // slot 0 is never given out (sub_82275400)

constexpr uint32_t kInfoHandle = 48;                // handle inside a 96-byte gamer info
constexpr uint32_t kGamerHandle = 16 + kInfoHandle;  // a gamer object keeps its info at +16

inline uint32_t Load32(const uint8_t* base, uint32_t ea) {
    uint32_t v;
    std::memcpy(&v, base + ea, sizeof(v));
    return __builtin_bswap32(v);
}
inline uint64_t Load64(const uint8_t* base, uint32_t ea) {
    return (uint64_t(Load32(base, ea)) << 32) | Load32(base, ea + 4);
}
inline uint32_t Load16(const uint8_t* base, uint32_t ea) { return (uint32_t(base[ea]) << 8) | base[ea + 1]; }

inline uint32_t SessionAt(const uint8_t* base, uint32_t net, uint32_t i) {
    const uint32_t sessions = Load32(base, net + kNetSessions);
    return sessions ? sessions + kSessionBytes * i : 0;
}

// The join handler also serves standalone member lists with no game room.
inline uint32_t GameSession(const uint8_t* base, uint32_t net, uint32_t members) {
    for (uint32_t i = 0; i < kSessions; ++i) {
        const uint32_t room = SessionAt(base, net, i);
        if (room && room + kMembers == members) return room;
    }
    return 0;
}

// Does the room already hold this player, present or gone during the race?
inline bool InRoom(const uint8_t* base, uint32_t session, uint64_t handle) {
    for (uint32_t i = 0; i < kEntries; ++i) {
        const uint32_t gamer = Load32(base, session + kSessionEntries + 4 * i);
        if (gamer && Load64(base, gamer + kGamerHandle) == handle) return true;
    }
    return false;
}

inline bool IsLocal(const uint8_t* base, uint32_t net, uint64_t handle) {
    const uint32_t gamers = Load32(base, net + kNetLocalGamers);
    if (!gamers) return false;
    for (uint32_t i = 0; i < kLocalGamers; ++i)
        if (Load64(base, gamers + kLocalGamerBytes * i + kGamerHandle) == handle) return true;
    return false;
}

// The registry's object of a remote player, 0 for none.
inline uint32_t FindRemote(const uint8_t* base, uint32_t net, uint64_t handle) {
    const uint32_t registry = Load32(base, net + kNetRegistry);
    if (!registry) return 0;
    const uint32_t array = Load32(base, registry + 8);
    const uint32_t count = Load16(base, registry + 12);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t gamer = Load32(base, array + 4 * i);
        if (gamer && Load64(base, gamer + kGamerHandle) == handle) return gamer;
    }
    return 0;
}

inline uint32_t FreeEntries(const uint8_t* base, uint32_t session) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < kEntries; ++i) n += Load32(base, session + kSessionEntries + 4 * i) == 0;
    return n;
}

inline uint32_t FreeObjects(const uint8_t* base, uint32_t net) {
    const uint32_t registry = Load32(base, net + kNetRegistry);
    if (!registry) return 0;
    const uint32_t count = Load16(base, registry + 12), capacity = Load16(base, registry + 14);
    return count < capacity ? capacity - count : 0;
}

inline uint32_t FreeSlots(const uint8_t* base, uint32_t net) {
    const uint32_t connections = Load32(base, net + kNetConnections);
    if (!connections) return 0;
    uint32_t n = 0;
    for (uint32_t i = 1; i < kSlotCount; ++i)
        n += (base[connections + kSlots + kSlotBytes * i + kSlotFlags] & 0x80) != 0;
    return n;
}

inline bool HasSlot(const uint8_t* base, uint32_t net, uint32_t gamer) {
    const uint32_t connections = Load32(base, net + kNetConnections);
    if (!connections || !gamer) return false;
    for (uint32_t i = 1; i < kSlotCount; ++i)
        if (Load32(base, connections + kSlots + kSlotBytes * i + kSlotGamer) == gamer) return true;
    return false;
}

// Can the game add this player to the room without running out of any table?
inline bool HasPlace(const uint8_t* base, uint32_t net, uint32_t session, uint64_t handle) {
    if (InRoom(base, session, handle)) return true;
    if (IsLocal(base, net, handle)) return true;  // takes no remote place, and is added to an empty room
    if (FreeEntries(base, session) == 0) return false;
    const uint32_t gamer = FindRemote(base, net, handle);  // known through another of the game's sessions
    if (gamer == 0 && FreeObjects(base, net) == 0) return false;
    return HasSlot(base, net, gamer) || FreeSlots(base, net) != 0;
}

inline uint32_t MemberCount(const uint8_t* base, uint32_t session) {
    const uint32_t n = Load32(base, session + kMembers + kMemberCount);
    return n <= kMaxMembers ? n : 0;
}
inline uint32_t MemberAt(const uint8_t* base, uint32_t session, uint32_t i) {
    return Load32(base, session + kMembers + kMemberPointers + 4 * i);
}

inline bool StillWaiting(const uint8_t* base, uint32_t net, uint32_t session, uint64_t handle) {
    if (!GameSession(base, net, session + kMembers) || InRoom(base, session, handle)) return false;
    for (uint32_t i = 0, count = MemberCount(base, session); i < count; ++i) {
        const uint32_t member = MemberAt(base, session, i);
        if (member && Load64(base, member + kInfoHandle) == handle) return true;
    }
    return false;
}

// Members the room's list has and the game's tables do not: they wait for a place.
inline uint32_t Waiting(const uint8_t* base, uint32_t session) {
    uint32_t n = 0;
    for (uint32_t i = 0, count = MemberCount(base, session); i < count; ++i) {
        const uint32_t member = MemberAt(base, session, i);
        n += member && !InRoom(base, session, Load64(base, member + kInfoHandle));
    }
    return n;
}

// Host side: may this player be let in? Members still waiting come first. A racer who dropped and comes back during
// the race takes the place kept for it.
inline bool MayAdmit(const uint8_t* base, uint32_t net, uint32_t session, uint64_t handle) {
    if (InRoom(base, session, handle)) return true;
    const uint32_t waiting = Waiting(base, session);
    if (FreeEntries(base, session) <= waiting) return false;
    // As in HasPlace, another session may already hold the object or both
    // the object and the connection. Reserve only what the join will use.
    const uint32_t gamer = FindRemote(base, net, handle);
    if (!gamer && FreeObjects(base, net) <= waiting) return false;
    return HasSlot(base, net, gamer) || FreeSlots(base, net) > waiting;
}

}  // namespace larecomp::net_places

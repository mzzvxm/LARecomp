// The per-peer send list of the game's net manager (the object built at 0x8226EA78 by sub_82298BB8): 20-byte
// records, a u16 count at +8, a u16 capacity at +10, the array pointer at +4. The game builds it with room for
// 15 records and sub_82298C20 appends without looking at the capacity, so the 16th remote player writes past
// the end of the heap block. Pure rules, shared by the hooks in net_peer_list.cpp and their test.
#pragma once

#include <cstdint>

namespace larecomp::net_peer_list {

constexpr uint32_t kRecordBytes = 20;
// One record per remote slot of the 31-slot gamer table (slot 0 is the local gamer).
constexpr uint32_t kRemoteSlots = 30;
constexpr uint32_t kGameCapacity = 15;  // what assignment of 0xF to r4 at 0x8226EA74 asks for
constexpr uint32_t kCapacity = kRemoteSlots;

// May another record be appended to a list holding `count` of `capacity`?
inline bool CanAppend(uint32_t count, uint32_t capacity) { return capacity != 0 && count < capacity; }

}  // namespace larecomp::net_peer_list

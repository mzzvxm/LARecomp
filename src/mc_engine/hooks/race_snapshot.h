#pragma once
// Where the game's race snapshot keeps each car's record. No game and no SDK
// here, so race_snapshot_test.cpp can check it.
//
// The game keeps the cars of a race twice, as they were at the start and at the
// finish, to put them back again. Both lists have room for 8 records inside one
// object (sub_82261128, 2624 bytes), and the four loops that fill and read them
// (sub_82261600, sub_82261918, sub_82261770, sub_82261A88) go on past 8 without
// looking. The ninth car onwards writes over the object's other fields, and the
// sixteenth writes past the object, into whatever the game allocated next.
// Records past the eighth are kept in a block of our own instead.

#include <cstdint>

namespace mc::race_snapshot {

constexpr uint32_t kRecordSize = 112;
constexpr uint32_t kGameRecords = 8;
constexpr uint32_t kMaxRecords = 32;
constexpr uint32_t kStartList = 16;    // offset of the start list in the object
constexpr uint32_t kFinishList = 912;  // offset of the finish list
constexpr uint32_t kExtraListSize = (kMaxRecords - kGameRecords) * kRecordSize;
constexpr uint32_t kExtraSize = 2 * kExtraListSize;

// The address to use for `record`, which the game worked out as the list's start
// plus 112 for each car before it. `extra` is our block, kExtraSize bytes, or 0
// if there is none. Without one the eighth record is used again, which loses a
// car's place but writes nowhere it shouldn't.
constexpr uint32_t Record(uint32_t object, uint32_t list, uint32_t record, uint32_t extra) {
    const uint32_t first = object + list;
    if (record < first + kGameRecords * kRecordSize) return record;
    uint32_t index = (record - first) / kRecordSize;
    if (!extra) return first + (kGameRecords - 1) * kRecordSize;
    if (index >= kMaxRecords) index = kMaxRecords - 1;
    const uint32_t list_block = extra + (list == kStartList ? 0 : kExtraListSize);
    return list_block + (index - kGameRecords) * kRecordSize;
}

}  // namespace mc::race_snapshot

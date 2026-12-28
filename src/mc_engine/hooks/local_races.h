#pragma once

#include <cstdint>

namespace mc::local_races {

// The local race filter puts the first race at the front and fills from there.
// It counts the unused slots too. Their index is -1, which the history lookup
// treats as a race the player hasn't tried yet.
inline uint16_t TrimEmptyTail(uint8_t* list, const uint8_t* entries) {
    // Big-endian count at +4, capacity at +6. Each entry has its index at +4.
    const uint16_t count = (uint16_t(list[4]) << 8) | list[5];
    uint16_t used = count;
    while (used > 1) {
        const uint8_t* index = entries + 8 * (used - 1) + 4;
        if (index[0] != 0xff || index[1] != 0xff || index[2] != 0xff || index[3] != 0xff) break;
        --used;
    }
    if (used != count) {
        list[4] = static_cast<uint8_t>(used >> 8);
        list[5] = static_cast<uint8_t>(used);
    }
    return count - used;
}

}  // namespace mc::local_races

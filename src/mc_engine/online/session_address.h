#pragma once

#include <cstdint>
#include <cstring>

namespace larecomp::online {

// sub_82501A88 compares the entire XNADDR, including the port and MAC.
constexpr unsigned kAddressBytes = 36;

inline bool SameAddress(const uint8_t* a, const uint8_t* b) {
    return std::memcmp(a, b, kAddressBytes) == 0;
}

// Only update the network identity. The local gamer owns the rest of its record.
inline bool RefreshGamerAddress(uint8_t* gamer, const uint8_t* presence, unsigned slot) {
    if (slot >= 4 || !(presence[92] & gamer[92] & 0x80) || std::memcmp(presence + 72, gamer + 72, 4) != 0 ||
        presence[72] || presence[73] || presence[74] || presence[75] != slot ||
        SameAddress(gamer, presence))
        return false;
    std::memcpy(gamer, presence, kAddressBytes);
    return true;
}

}  // namespace larecomp::online

#pragma once

#include <cstdint>

namespace larecomp::online {

// System Link can still have the offline player record after ONLINE was switched on.
// The relay assigns addresses in 10/8. Both arguments are in host byte order.
constexpr bool KeepSessionAddress(uint32_t session, uint32_t player) {
    return (session >> 24) == 10 && player == 0x7F000001u;
}

}  // namespace larecomp::online

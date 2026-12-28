#pragma once
//
// TIS Modular rims in the garage for every player, offline and online, from the
// start.
//
// When the garage opens the wheels menu, sub_826A49F8 reads the career stat
// tREW[1] and tests r3 != 0 at 0x826A4A54 to decide whether to clear or set the
// hidden bit (0x10) on the UI state "rim_tis_m". Answering unlocked here leaves
// the player's save untouched: nothing is written to tREW[1], so a save moved
// back to an older version stays clean.
//
// Pure: no guest memory, no ReXGlue.

#include <cstdint>

namespace mcla::hooks {

// UI state flags offset +16 bit that hides the "rim_tis_m" brand tab in the
// garage rim list (sub_826A49F8).
inline constexpr uint32_t kTisRimsHiddenBit = 0x10u;

// Value handed to sub_826A49F8's non-zero check at 0x826A4A54: always non-zero
// (unlocked), preserving an existing non-zero stat value when present.
inline constexpr uint32_t TisRimsUnlockStatValue(uint32_t stat_value) {
    return stat_value ? stat_value : 1u;
}

// Updated UI state flags for "rim_tis_m" under the unlock rule (clears the
// hidden bit while keeping every other flag bit intact).
inline constexpr uint32_t TisRimsMenuStateFlags(uint32_t current_flags, uint32_t stat_value) {
    return TisRimsUnlockStatValue(stat_value) != 0 ? (current_flags & ~kTisRimsHiddenBit)
                                                   : (current_flags | kTisRimsHiddenBit);
}

}  // namespace mcla::hooks

#pragma once
// Racers 17..31 of a race (race_data_extra.cpp).
#include <cstdint>

namespace race_data_extra {

inline constexpr int kGameRacers = 16;    // entries of the game's own arrays
inline constexpr int kMaxRacers = 31;     // the largest room
inline constexpr int kExtraRacers = kMaxRacers - kGameRacers;
inline constexpr uint32_t kEntrySize = 192;
inline constexpr uint32_t kExtraSize = kExtraRacers * kEntrySize;
inline constexpr int kLapSlots = 15;      // lap times kept by an entry

// Where entry `index` of the race data at `race_data` is, for any index.
// 0 when there is no such entry (an extra one that was never written).
uint32_t Entry(uint32_t race_data, int index);

}  // namespace race_data_extra

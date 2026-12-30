#pragma once
//
// The crew tag beside a player's name in the game's own player lists.

#include <cstdint>

namespace larecomp::crew {

// After the UI update, on the game thread: keeps the crew list fresh (crew_client.h) and
// gives every row of the lists its plate.
void PlatesTick(uint8_t* base);

}  // namespace larecomp::crew

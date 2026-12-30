#pragma once
//
// The crew tag in front of a player's name in the game's own player lists.

#include <cstdint>

namespace larecomp::crew {

// After the UI update, on the game thread: keeps the crew list fresh (crew_client.h) and
// gives every row of the lists its plate.
void PlatesTick(uint8_t* base);

// True for a character made here (a plate or its letters): its colors are the crew's.
bool OwnsCharacter(uint32_t character);

}  // namespace larecomp::crew

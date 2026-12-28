// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// REPAIR BODYWORK of the pause menu in an online room: the car looks new again,
// for this player and for the others, and nothing else changes. The damage that
// ends in a wreck and the nitro stay as they are.
//

namespace larecomp::cosmetic_repair {

// Repairs the looks of the local player's car, and says so in the online pop-up. A wrecked car is
// left alone, as the game is about to put it back itself, and the player is told. The game's thread.
void RepairLocalCar();

}  // namespace larecomp::cosmetic_repair

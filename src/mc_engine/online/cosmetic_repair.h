// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// REPAIR BODYWORK of the pause menu in an online room: the car looks new again,
// for this player and for the others, and nothing else changes. The damage that
// ends in a wreck and the nitro stay as they are.
//

namespace larecomp::cosmetic_repair {

// Repairs the looks of the local player's car. Nothing happens to a wrecked car: the game is
// about to put it back itself. The game's thread.
void RepairLocalCar();

}  // namespace larecomp::cosmetic_repair

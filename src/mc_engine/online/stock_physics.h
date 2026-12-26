#pragma once

#include <string>

namespace larecomp::stock_physics {

// Online every car runs on the physics of the game's own files, and offline on whatever the mods made of it. The change is
// made in the loaded file, both ways, without a restart (stock_physics.cpp).

// Game thread, once a frame: notices online going on or off.
void Tick();

// Whether a mod changed this car's physics and online holds them back. `vehicle` in lower case ("vp_vw_golf_83"). False
// until the car was loaded once.
bool HeldBack(const std::string& vehicle);

// Whether the player is in Goal Attack or the tournament. Game thread.
bool InTimedEvent();

}  // namespace larecomp::stock_physics

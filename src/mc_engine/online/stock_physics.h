#pragma once

namespace larecomp::stock_physics {

// Online every car runs on the physics of the game's own files, and offline on whatever the mods made of it. The change is
// made in the loaded file, both ways, without a restart (stock_physics.cpp).

// Game thread, once a frame: notices online going on or off.
void Tick();

}  // namespace larecomp::stock_physics

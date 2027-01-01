#pragma once

#include <string>

namespace larecomp::stock_physics {

// In a room, and in the events of one player that post times when they begin with online on (Goal Attack, the tournament),
// every car runs on the physics of the game's own files, and everywhere else on whatever the mods made of it. The change is made in the
// loaded file, both ways, without a restart (stock_physics.cpp). In a room, a car of one of the server's own mods runs on that
// server's copy of its physics instead (server_tunes.h).

// Game thread, once a frame: notices the rule coming into force or going out of it.
void Tick();

// Whether a mod changed this car's physics, in force or not. `vehicle` in lower case ("vp_vw_golf_83"). False until the car
// was loaded once.
bool Modded(const std::string& vehicle);

// Whether the player is in Goal Attack or the tournament. Game thread.
bool InTimedEvent();

}  // namespace larecomp::stock_physics

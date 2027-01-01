#pragma once

#include <string>

namespace larecomp::stock_physics {

// In a room, and in the events of one player that post times when they begin with online on (Goal Attack, the tournament),
// every car runs on the physics of the game's own files, and everywhere else on whatever the mods made of it. The change is made in the
// loaded file, both ways, without a restart (stock_physics.cpp). In a room, a car of one of the server's own mods runs on that
// server's copy of its physics instead (server_tunes.h).

// Game thread, once a frame: notices the rule coming into force or going out of it.
void Tick();

// What a mod's physics of a car come to online, in force or not.
enum class Standing {
    kNone,     // nothing to tell: no mod changed it, it was not loaded yet, or the server has not been asked yet
    kStock,    // it runs on the game's
    kAllowed,  // a room of this server lets it keep them
    kEdited,   // the server allows this car, but the file here is not the server's: a room puts it on the server's
};
// `vehicle` in lower case ("vp_vw_golf_83").
Standing StandingOf(const std::string& vehicle);

// Whether the player is in Goal Attack or the tournament. Game thread.
bool InTimedEvent();

}  // namespace larecomp::stock_physics

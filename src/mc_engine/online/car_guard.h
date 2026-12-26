#pragma once
//
// Rigged car configs: broken vinyl layers and tuning values the game cannot
// make (car_guard.cpp).
//

#include <cstdint>
#include <string>

namespace larecomp::car_guard {

// After the save is read into the garage (sub_822D2258): with online on, fixes
// every car the profile holds and keeps what was changed, so the player is told
// once they drive that car. With online off the garage is left alone until
// online is switched on (Tick).
void AfterSaveLoad(uint8_t* base);

// Per-frame, game thread: shows a queued warning once the world is up (another
// player's car, or the garage car being driven), and puts the borrowed dialog
// text back after the dialog closes.
void Tick();

// `vehicle` ("vp_vw_golf_83") was put back on the game's physics because online is on (stock_physics.cpp). The player is
// told once they drive it, unless online is off again by then.
void StockPhysicsOnline(const std::string& vehicle);

}  // namespace larecomp::car_guard

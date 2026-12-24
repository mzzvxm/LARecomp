#pragma once

namespace larecomp::achievement_test {

// Once a frame on the guest main thread. With the debug setting mcla_test_achievement set to an achievement id, hands that
// id to the game's own queue of earned achievements, once, after the player has been in the game for a few seconds, so the
// whole path (the game's write, the save file, the notification, the list) can be seen without playing for it.
void Tick();

}  // namespace larecomp::achievement_test

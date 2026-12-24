#pragma once

namespace larecomp::online {

// Has the online client take server names from a lookup on another thread. Called once, when the game starts.
void StartNameResolver();

}  // namespace larecomp::online

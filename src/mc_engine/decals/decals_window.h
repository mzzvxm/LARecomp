#pragma once
// What the decals window (decals_ui.cpp) reads from the game and asks of it. Any thread.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "decal_library.h"

namespace larecomp::decals {

struct WindowView {
    std::map<uint32_t, uint32_t> mine;  // decal -> layers of the player's car that show it
};
// As of the last second.
WindowView GetWindowView();

Library& MyDecals();
// After MyDecals() changed: the game takes the new pictures now, not at the next look.
// Reads the folder.
void MyDecalsChanged();

}  // namespace larecomp::decals

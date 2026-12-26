#pragma once
// What the decals window (decals_ui.cpp) reads from the game and asks of it. Any thread.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "decal_library.h"

namespace larecomp::decals {

Library& MyDecals();
// After MyDecals() changed: the game takes the new pictures now, not at the next look.
// Reads the folder.
void MyDecalsChanged();

}  // namespace larecomp::decals

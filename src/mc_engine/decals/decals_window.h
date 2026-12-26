#pragma once
// What the decals window (decals_ui.cpp) reads from the game and asks of it. Any thread.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "decal_library.h"
#include "decal_online.h"

namespace larecomp::decals {

struct WornDecal {
    uint32_t index = 0;
    Online::State state;
};
struct RoomCar {
    uint64_t number = 0;  // the player's
    std::string name;
    std::vector<WornDecal> decals;
};
struct WindowView {
    std::map<uint32_t, uint32_t> mine;  // decal -> layers of the player's car that show it
    std::vector<RoomCar> room;          // everyone else, in the order of the room
};
// As of the last second.
WindowView GetWindowView();

Library& MyDecals();
// After MyDecals() changed: the game takes the new pictures now, not at the next look.
// Reads the folder.
void MyDecalsChanged();

SharedBytes WornPicture(uint32_t index);  // packed; null: not here (yet)
// The picture becomes one of the player's own, if its owner lets it. Writes a file.
bool SaveWorn(uint32_t index, const std::string& player);
void ReportWorn(uint32_t index);
uint64_t DownloadedSize();  // reads the folder
void ClearDownloaded();

}  // namespace larecomp::decals

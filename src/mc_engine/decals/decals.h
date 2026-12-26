#pragma once
// Player-made decals inside the game: the vinyl editor's CUSTOM tab, the shapes and
// icons behind it, and their numbers on the way to and from other machines.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct PPCContext;

namespace larecomp::decals {

// The CUSTOM tab in the text of the game's vinyl menu. False, and nothing changed, if
// the text is not what is expected.
bool AmendShapesMenu(std::string& text);

// Once a frame on the game's thread.
void Tick(uint8_t* base);

// A car's block (CarConfig + 64) going out and coming in (hooks/rim_index.cpp).
void ExportBegin(uint8_t* base, uint32_t block);
void ExportEnd(uint8_t* base, uint32_t block);
void ImportDone(uint8_t* base, uint32_t block);

// A car's model is being drawn (hooks/car_damage_texture.cpp).
void ModelSeen(uint8_t* base, uint32_t model);

}  // namespace larecomp::decals

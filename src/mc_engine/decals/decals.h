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

// The decals a vinyl file carries after its layers. Export: the section for the shapes
// used. Import: every shape number of the file that is ours -> the number to use here,
// 0xFFFF when the picture is not in the file. Import adds missing pictures to the
// player's own decals.
void FileSection(const std::vector<uint16_t>& shapes, std::vector<uint8_t>& out);
std::map<uint16_t, uint16_t> ReadFileSection(const uint8_t* data, size_t size,
                                             const std::string& name);

// The buttons of the DECALS page (menus/pause_menu.cpp). Game thread.
enum class Button { kClear, kPlayer, kSave, kReport };
std::string ButtonLabel(Button button);
void ButtonPressed(Button button);

}  // namespace larecomp::decals

#pragma once
// What the game does about a file it cannot unpack (damaged_file_core.h): one line in the log with the file, and one pop-up that
// closes the game.

#include <cstdint>
#include <filesystem>
#include <vector>

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp::damaged {

// Before the game starts. `game_root` is the folder with the game's archives.
void Install(rex::ui::IUISystem& ui, std::filesystem::path game_root);

// Any thread; only the first call does anything. `sample` is a piece of the stream's compressed bytes, possibly empty.
void Report(std::vector<uint8_t> sample);

}  // namespace larecomp::damaged

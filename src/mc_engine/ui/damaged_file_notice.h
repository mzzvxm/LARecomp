#pragma once
// The pop-up for a file the game cannot unpack (hooks/damaged_file.h). Its one button closes the game.

#include <string>

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp::damaged {

// Any thread. Where nothing gets drawn for a while, the system's own message box says the same and the game closes after it.
void ShowDamagedFileNotice(rex::ui::IUISystem& ui, std::string title, std::string text);

}  // namespace larecomp::damaged

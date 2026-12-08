#pragma once
// The text window that renames an owned car (Start or Select on the garage's
// "manage ride" list, hooks/vehicle_sort.cpp). The game has no text entry of its
// own, so this is one of LARecomp's panels.

#include <string>

namespace rex::ui {
class IUISystem;
}

namespace larecomp {

void StartVehicleRename(rex::ui::IUISystem& ui);

// Game thread. Shows the window with `current` in the field.
void OpenVehicleRename(const std::string& current);

// True from OpenVehicleRename until the window is gone and the keys that closed
// it are up, so the menu behind never sees them. Any thread.
bool VehicleRenameCapturesInput();

// Game thread. The typed name, once, after the player saved it. Not set when the
// window was cancelled.
bool TakeVehicleRename(std::string& name);

}  // namespace larecomp

#pragma once
//
// The steering wheel setup window. The steps are in wheel/wheel_setup_core.h and run on the wheel thread
// (wheel/wheel_setup_view.h); this draws the current one and sends the player's choices back.
//

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp {

// UI thread, once, after the window is open.
void StartWheelSetupWindow(rex::ui::IUISystem& ui);

}  // namespace larecomp

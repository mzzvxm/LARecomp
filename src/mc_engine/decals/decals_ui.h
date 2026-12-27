#pragma once
//
// The decals window (ImGui): the Decals tab of the online window (ui/hub.h). The
// player's own pictures with a preview, the ones the players in the room wear, and the
// settings of both. Input works like the server browser's: the game gets none while it
// is open.
//

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp {

// UI thread, once (StartServerBrowser calls it): adds the window to the UI system, which owns it.
void StartDecalsWindow(rex::ui::IUISystem& ui);

// True while the window is open.
bool DecalsCapturesInput();
// Shows the window on its Decals tab. Any thread.
void DecalsWindowOpen();

}  // namespace larecomp

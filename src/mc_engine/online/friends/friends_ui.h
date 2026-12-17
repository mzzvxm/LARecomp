// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The friends window (ImGui, Ctrl+F = ui.bind.friends): the list, requests,
// recent players, adding by code and privacy. Everything it does goes through
// friends.h. Input works like the identity window's: the game gets none while
// it is open.
//

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp {

// UI thread, once, after the window is open.
void StartFriendsWindow(rex::ui::IUISystem& ui);

// The key: LarecompApp::StartOverlays binds it to this through a hotkey overlay.
void FriendsKeyPressed();
// Opens the window on its next frame (the pause menu's FRIENDS rows). Any thread.
void FriendsWindowOpen();

// True while the window is open.
bool FriendsCapturesInput();

}  // namespace larecomp

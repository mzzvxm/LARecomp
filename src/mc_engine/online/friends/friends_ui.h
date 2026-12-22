// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The friends window (ImGui, F6 = ui.bind.friends): the list, requests,
// recent players, adding by code and privacy. Everything it does goes through
// friends.h. Input works like the identity window's: the game gets none while
// it is open.
//

#include <cstdint>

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
// Opens it on the card of the player the game knows by `xuid` (GAMER CARD). Any thread.
void FriendsCardOpen(uint64_t xuid);

// The player's own card, drawn into the window that is being built (the profile tab).
void FriendsDrawOwnCard();

// True while the window is open.
bool FriendsCapturesInput();

}  // namespace larecomp

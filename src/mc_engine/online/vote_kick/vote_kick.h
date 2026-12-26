// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Vote to kick, the game's side (protocol/vote_protocol.h): the relay says when
// this player was voted out of the room, or sent away by the server's owner. The
// game shows why and leaves the room.
//

#include <cstddef>
#include <cstdint>

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp::vote_kick {

// Starts listening (the UI system owns what does). UI thread, once, after the window is open.
void StartVoteKick(rex::ui::IUISystem& ui);

// A message of type vote::kFromRelay. The SDK's receive thread.
void OnTitleMessage(const uint8_t* body, size_t len);

// Leaves the room when told to. The game's thread, every frame.
void GuestTick();

}  // namespace larecomp::vote_kick

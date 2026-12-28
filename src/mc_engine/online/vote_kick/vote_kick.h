// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Vote to kick, the game's side (protocol/vote_protocol.h): the ROOM tab of the
// online window (F6), where a vote is called, the panel every player of the room
// votes in (F1 yes, F2 no, or a hold of the D-pad up or down), and leaving the
// room when the vote, or the server's owner, says so. The relay counts the votes
// and keeps a kicked player out; a game that ignores it gains nothing.
//

#include <cstddef>
#include <cstdint>

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp::vote_kick {

// Creates the panel and the tab (the UI system owns them). UI thread, once, after the window is open.
void StartVoteKick(rex::ui::IUISystem& ui);

// A message of type vote::kFromRelay. The SDK's receive thread.
void OnTitleMessage(const uint8_t* body, size_t len);

// Leaves the room when told to. The game's thread, every frame.
void GuestTick();

// A vote waits for this player's F1 or F2, so those keys do nothing else. UI thread.
bool TakesVoteKeys();

// The game's own player list (gamer_list_button.cpp) is on screen: call it every
// frame it is, so the relay is asked who can be voted on. Any thread.
void PlayerListShown();

// The relay takes a vote on this player of the room now. Any thread.
bool CanCallVoteOn(uint32_t vip);

// Calls a vote to kick this player; a refusal shows in the online pop-up. Any thread.
void CallVoteOn(uint32_t vip);

// The ROOM tab is open. Any thread.
bool RoomCapturesInput();

}  // namespace larecomp::vote_kick

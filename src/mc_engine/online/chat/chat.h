// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Text chat of an online session, carried by the relay
// (protocol/chat_protocol.h) over the SDK's title channel. The chat key
// (ui.bind.chat) opens the box, Enter sends, Esc closes; a click on a name
// mutes that player until the game is closed. Nothing is written to disk.

#include <string>

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace larecomp {

// Creates the dialog (the UI system owns it). UI thread, once, after the window is open.
void StartChat(rex::ui::IUISystem& ui);

// The chat key. UI thread.
void ChatKeyPressed();

// The box is open, so the game's keyboard and mouse are not its own. Any thread.
bool ChatCapturesInput();

// A note in this player's own chat, about something this game noticed. Nothing is sent. Shown once the session is up,
// or dropped if that takes long. Any thread.
void ChatNote(std::string text);

// Tells the room about this player's own car (chat::kCarNotice goes in front). Sent with the chat switched off too: it is
// for the others. Any thread.
void ChatCarNotice(const std::string& text);

}  // namespace larecomp

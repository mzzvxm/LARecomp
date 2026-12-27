// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <rex/ui/ui_system.h>

namespace mcla::ui {

// A save the player asked for did not happen: a panel says so for a few
// seconds. `refused`: the game is not saving now. `stays_open`: the game was to
// close after it and does not. Any thread.
void ShowSaveNotice(bool refused, bool stays_open);

// Nothing was saved: the older save would have been replaced, and asking once
// more does it. `quit`: the row asked was QUIT GAME. Any thread.
void ShowSaveReplaceNotice(bool quit);

// Adds the dialog that draws it. UI thread; the UI system owns it.
void StartSaveNotice(rex::ui::IUISystem& ui);

}  // namespace mcla::ui

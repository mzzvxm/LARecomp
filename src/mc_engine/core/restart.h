#pragma once

#include <functional>

namespace rex::ui {
class IUISystem;
}

namespace mcla {

// Queues the in-game restart on the UI thread: save pending settings, wait for saves, start the
// replacement, then close this game. Calls on_failure on the UI thread if it cannot start.
// by_game: the game asked for it (title_exit_rules.h); the new one is told so.
void RequestGameRestart(rex::ui::IUISystem& ui, std::function<void()> on_failure, bool by_game = false);

// Starts larecomp.exe again with this process's command line, plus an inheritable handle to this
// process for the new one to wait on (WaitForRestartedGame). Only that handle is inherited. The caller
// saves the settings and waits for saves first, and closes the game after. False if it could not
// start the new one (logged); then the caller should keep playing. On Linux the new game gets this
// process's id on its command line instead of a handle. It starts the game itself: a game that is an
// AppImage is started from its own file (its mount goes away when this game closes); the launcher's
// AppImage variables, which a launcher-started game inherits, are never taken for the game's own
// (os/appimage_env.h).
bool RelaunchGame(bool by_game = false);

// Called first thing at start: when this process was started by RelaunchGame, waits for the old one
// to be gone (up to 30 s) before the settings, the saves or the window are touched; if it is still
// there after that, says so and quits rather than run beside it (two games would both write the
// career save or use the same mod archive). Returns true once a restart handoff has completed.
// Returns false on a normal start.
bool WaitForRestartedGame();

}  // namespace mcla

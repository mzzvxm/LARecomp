// AUTO in the game (server_auto_control.h): the settings it reads and writes, and when it is asked.
// Every call before StartForGame does nothing.
#pragma once

#include <optional>
#include <string>

namespace larecomp::server_auto {

// Reads what the player saved and starts asking the servers. After server_alias::StartForGame.
void StartForGame();
// Online is about to be switched on. Waits for the answers, one second at most.
void BeforeOnline();
// Once a frame in the menus.
void GameTick();
// SYSTEM LINK is up: the counts are kept fresh while online.
void MenuShown();
// The server browser is up: while online is on, answers that have grown old are asked for again.
void BrowserShown();
// Quick Match is about to search: the server it should run on instead, if any.
std::optional<std::string> QuickMatch();
// Joining a friend on the other official server (friends/friend_visit.h).
std::optional<std::string> OtherOfficial();
// The caller changed server for now (SystemLinkRelayRequest's for_now), to join somebody there.
void Visiting();
// The player named a server. True when AUTO was on, for ChoiceFailed.
bool ChooseServer();
void ChoiceFailed(bool was_auto);

bool Auto();
void SetAuto(bool on);
// "AUTO (US)", "US", "EUROPE" or "CUSTOM".
std::string Label();

}  // namespace larecomp::server_auto

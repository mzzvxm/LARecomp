#pragma once
//
// A save the player asks for (player_save.cpp, player_save_rules.h).

#include <cstdint>
#include <string>

// The pause menu's save row, amended as the menu file is opened.
bool AmendPauseMenu(std::string& text, std::string* missing = nullptr);
// Game thread, an event about to be posted (`name`, a guest string). True: it
// was that row's own, and there is nothing to post.
bool PlayerSaveEvent(uint8_t* base, uint32_t name);
// Game thread. The caller's row sends the game's CAREER_AUTOSAVE right after.
// `ready` false: what was to be saved could not be prepared. `then_close`, when
// given, runs once the save is written.
void PlayerSaveRequest(uint8_t* base, bool ready, void (*then_close)());
// A career was loaded or saved in this run. Game thread.
bool PlayerSaveLoaded(const uint8_t* base);
// The game's own autosave, where it takes one; nothing is said when it does not. Game thread.
void PlayerSaveQuietly(uint8_t* base);
// Game thread, every UI update.
void PlayerSaveTick(uint8_t* base);

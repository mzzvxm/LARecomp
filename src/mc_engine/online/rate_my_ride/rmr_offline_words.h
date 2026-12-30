#pragma once
//
// What Rate My Ride says when it has nothing to show and online is off.
//
// The mode then reads the list kept on this PC, and the game's own text for an empty answer says the server
// is empty, which reads as ours being down. While that is the case, a lookup of the game's text reads ours
// instead (menus/string_table.cpp). An empty server that was really asked keeps the game's words.
// Apart from the hook so that rmr_offline_words_test.cpp can run the rule without the game.
//
#include <atomic>
#include <cstdint>
#include <string_view>

namespace rmr::offline_words {

inline constexpr const char* kGameKey = "RMR_NoRecordsDesc";
inline constexpr const char* kKey = "PM_RxRmrOffline";
// Dialog lines hold 36 characters. ONLINE is the row of that name in the pause menu's SYSTEM LINK page.
inline constexpr const char* kWords =
    "You're playing offline, so only\n"
    "cars from this PC show up here.\n"
    "Turn ONLINE on in SYSTEM LINK\n"
    "to see everyone's.";

// Set once kWords is in the game's string table under kKey: looking a key up that is not there would not
// give the words.
inline std::atomic<bool> g_ready{false};

// The key a lookup of `asked` reads. `no_records` and `own` are the hashes of kGameKey and kKey. With
// rmr_server "local" the list on this PC is what the player chose, and switching ONLINE on changes nothing.
inline uint32_t LookupKey(uint32_t asked, uint32_t no_records, uint32_t own, bool ready, bool online,
                          std::string_view rmr_server) {
  if (asked != no_records || !ready || online || rmr_server == "local") return asked;
  return own;
}

}  // namespace rmr::offline_words

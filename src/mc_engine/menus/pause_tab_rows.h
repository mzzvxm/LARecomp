#pragma once

#include <cstdint>
#include <initializer_list>

namespace mcla_menu {

// Save is moved on every population of the tab. Move the quit row too so
// that appending Save again cannot leave it below Quit on the next pause.
template <typename Detach, typename Append>
void PlacePauseTabRows(uint32_t tab, uint32_t save, uint32_t quit, Detach detach, Append append) {
    detach(save);
    append(tab, save);
    if (quit) {
        detach(quit);
        append(tab, quit);
    }
}

// The rows that are only there while online, in this order right below `anchor`
// (the game's PROPOSE A CHALLENGE). A row off the tab is not listed at all.
// Without an anchor they go to the end. Rows that could not be made are 0.
template <typename Detach, typename Append, typename InsertAfter>
void PlaceOnlineRows(uint32_t tab, uint32_t anchor, std::initializer_list<uint32_t> rows, bool online,
                     Detach detach, Append append, InsertAfter insert_after) {
    uint32_t above = anchor;
    for (const uint32_t row : rows) {
        if (!row) continue;
        detach(row);
        if (!online) continue;
        if (above) {
            insert_after(above, row);
            above = row;
        } else {
            append(tab, row);
        }
    }
}

}  // namespace mcla_menu

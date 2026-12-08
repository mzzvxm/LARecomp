#pragma once

#include <cstdint>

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

}  // namespace mcla_menu

// Which picture slot the layer list's empty row gets.
//
// The list shows ten rows: the used layers, then one empty row for a new layer
// while the surface has room. The game's refresh puts the "blank" picture into
// slot 24 + layers - ScrollOffset, where ScrollOffset is a number of the menu
// movie that the shape list also uses. Backing out of the shape list, it can
// still hold that list's position: the slot then lands on the wrong row, on
// another screen's picture, or before the table, and the game crashes.
#pragma once

#include <cstdint>

namespace larecomp::vinyl {

constexpr int kFirstLayerSlot = 24;
constexpr int kLayerRows = 10;

// `asked` is the slot the game computed. Returns the slot the empty row really
// has, or -1 when it is not on screen.
constexpr int BlankRowSlot(int layers, int asked) {
    const int64_t offset = int64_t(layers) - (int64_t(asked) - kFirstLayerSlot);
    // The list scrolls as far as the empty row. Allow one more: after a layer is
    // deleted at the bottom of a long list, the movie may not have scrolled back.
    const int64_t furthest = layers >= kLayerRows - 1 ? layers + 2 - kLayerRows : 0;
    const int64_t row = offset < 0 || offset > furthest ? layers : layers - offset;
    return row >= 0 && row < kLayerRows ? int(kFirstLayerSlot + row) : -1;
}

}  // namespace larecomp::vinyl

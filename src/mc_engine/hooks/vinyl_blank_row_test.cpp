// Test of vinyl_blank_row.h.
#include <cstdio>

#include "vinyl_blank_row.h"

namespace {

int g_failures = 0;

// The slot the game computes for a number of layers and the movie's ScrollOffset.
constexpr int Asked(int layers, int offset) { return 24 + layers - offset; }

void Expect(int layers, int offset, int want) {
    const int got = larecomp::vinyl::BlankRowSlot(layers, Asked(layers, offset));
    if (got == want) return;
    std::printf("layers %d, ScrollOffset %d: slot %d, wanted %d\n", layers, offset, got, want);
    ++g_failures;
}

}  // namespace

int main() {
    // The list unscrolled: the empty row follows the used ones.
    Expect(0, 0, 24);
    Expect(1, 0, 25);
    Expect(9, 0, 33);
    // Ten layers or more and unscrolled: the empty row is off screen.
    Expect(10, 0, -1);
    Expect(16, 0, -1);
    // The list's own scroll is kept.
    Expect(10, 1, 33);
    Expect(16, 7, 33);
    Expect(16, 3, -1);
    // A layer deleted with a long list at the bottom, the scroll not yet moved
    // back: 11 layers to 10, and 10 to 9. The game's own slot is kept.
    Expect(10, 2, Asked(10, 2));
    Expect(9, 1, Asked(9, 1));
    // The shape list's scroll left in the movie. With one layer: what was slot 2
    // in the game, then slots before the table.
    Expect(1, 23, 25);
    Expect(1, 28, 25);
    Expect(1, 300, 25);
    Expect(0, 40, 24);
    // Too small to make the slot bad, still the wrong row.
    Expect(3, 2, 27);
    // Past the end of a long list: the unscrolled list does not show the row.
    Expect(16, 40, -1);
    // A full surface has no empty row and never gets one.
    Expect(64, 54, -1);
    // Numbers that are none.
    Expect(2, -5, 26);
    if (larecomp::vinyl::BlankRowSlot(1, -2147483647 - 1) != 25) ++g_failures;

    // Whatever the movie holds, the slot is a layer row or nothing.
    for (int layers = 0; layers <= 64; ++layers) {
        for (int offset = -100; offset <= 1000; ++offset) {
            const int got = larecomp::vinyl::BlankRowSlot(layers, Asked(layers, offset));
            if (got == -1 || (got >= 24 && got <= 33)) continue;
            std::printf("layers %d, ScrollOffset %d: slot %d outside the rows\n", layers, offset, got);
            return 1;
        }
    }
    std::printf("vinyl blank row: %s\n", g_failures ? "FAIL" : "PASS");
    return g_failures ? 1 : 0;
}

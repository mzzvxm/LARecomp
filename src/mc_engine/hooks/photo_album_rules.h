// The photo album's rules that need no game (photo_album.cpp applies them).
#pragma once

#include <cstdint>

namespace larecomp::photo_album {

// Does the album's slot hold no photo? The game's own test (sub_8263C9C8): a downloaded album has the first `server_count` slots, the player's own has one bit per slot.
inline bool SlotEmpty(bool server_mode, uint32_t server_count, uint32_t slot_bits, uint32_t slot) {
  if (server_mode) return slot >= server_count;
  return slot >= 32u || (slot_bits & (1u << slot)) == 0;
}

// Is the preview picture wiped when the cursor lands on the slot? The highlighted slot fades into that picture, and the game decodes nothing into it for an empty slot: it would show
// whatever its memory holds, which before the first photo is what the world's passes left there, read as a picture (noise). While a new photo waits for its slot the picture is that
// photo and stays.
inline bool WipePreview(bool saving_snapshot, bool slot_empty) { return !saving_snapshot && slot_empty; }

}  // namespace larecomp::photo_album

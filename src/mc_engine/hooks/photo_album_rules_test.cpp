// Checks photo_album_rules.h. No game.
#include <cstdio>

#include "photo_album_rules.h"

namespace album = larecomp::photo_album;

int main() {
  int checks = 0, failed = 0;
  const auto check = [&](bool ok, const char* what) {
    ++checks;
    if (!ok) {
      ++failed;
      std::printf("FAILED: %s\n", what);
    }
  };
  for (uint32_t slot = 0; slot < 16; ++slot) {
    check(album::SlotEmpty(false, 0, 0, slot), "an album with no photos: every slot is empty");
    check(!album::SlotEmpty(false, 0, 0xFFFFu, slot), "a full album has no empty slot");
    check(album::SlotEmpty(false, 0, 0x0005u, slot) == (slot != 0 && slot != 2), "one bit a slot");
    check(album::SlotEmpty(true, 3, 0xFFFFu, slot) == (slot >= 3), "a downloaded album is counted, the bits are not read");
  }
  check(album::SlotEmpty(false, 0, 0xFFFFFFFFu, 32), "a slot outside the bits is empty");
  check(album::WipePreview(false, true), "an empty slot wipes the preview");
  check(!album::WipePreview(false, false), "a slot with a photo is decoded, not wiped");
  check(!album::WipePreview(true, true), "the new photo waiting for its slot stays");
  check(!album::WipePreview(true, false), "also over a slot with a photo");
  std::printf("photo_album_rules_test: %d checks, %d failed\n", checks, failed);
  return failed == 0 ? 0 : 1;
}

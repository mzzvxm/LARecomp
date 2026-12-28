#pragma once
//
// The controller pictures the game's prompts show now, for our own windows to draw the same ones. The painter
// (keyboard_native.cpp, game thread) puts them; the windows (UI thread) take them.

#include <array>
#include <cstdint>
#include <mutex>

#include "prompt_glyphs.h"

namespace larecomp::prompts {

class PromptPictures {
 public:
  // The picture of `slot`; the slot's version moves only when the pixels do.
  void Put(Slot slot, const Bitmap& picture) {
    std::lock_guard<std::mutex> lock(mutex_);
    Entry& e = entries_[static_cast<size_t>(slot)];
    if (e.picture.width == picture.width && e.picture.height == picture.height && e.picture.rgba == picture.rgba) return;
    e.picture = picture;
    ++e.version;
  }

  // Copies the picture into `out` and returns true when it moved since `version`. An empty picture means none.
  bool Take(Slot slot, uint32_t& version, Bitmap& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Entry& e = entries_[static_cast<size_t>(slot)];
    if (e.version == version) return false;
    version = e.version;
    out = e.picture;
    return true;
  }

 private:
  struct Entry {
    Bitmap picture;
    uint32_t version = 0;
  };
  mutable std::mutex mutex_;
  std::array<Entry, kSlotCount> entries_;
};

// The game's one store. Never destroyed.
inline PromptPictures& Pictures() {
  static PromptPictures* pictures = new PromptPictures();
  return *pictures;
}

}  // namespace larecomp::prompts

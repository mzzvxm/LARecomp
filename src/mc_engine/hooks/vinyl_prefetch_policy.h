#pragma once

#include <cstdint>

namespace mc::vinyl_prefetch {

// Decides how many shapes the vinyl shape prefetch may hold this frame.
// A real stall (no layer progress for kStallLimit) gives up for the rest of
// the regen.  A streamer allocation failure only pauses prefetch while the
// failure is reported: the flag is per-frame, so the next clean frame can
// take the shapes again instead of leaving the rest of the regen at the
// game's one-shape-at-a-time pace.
class Gate {
  public:
    void Reset() { gave_up = false; }
    bool GaveUp() const { return gave_up; }

    int32_t Want(bool stalled, bool alloc_failed, int32_t budget) {
        if (stalled) gave_up = true;
        if (gave_up || alloc_failed) return 0;
        return budget > 0 ? budget : 0;
    }

  private:
    bool gave_up = false;
};

}  // namespace mc::vinyl_prefetch

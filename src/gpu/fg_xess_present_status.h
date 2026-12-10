#pragma once

#include "fg_xess_multiplier.h"

namespace mcla::gpu {

struct XessFgPresentStats {
  uint64_t generated = 0, real = 0, status_failures = 0, skipped = 0;
  int last_skip = 0;

  bool Observe(XessFgMultiplier& multiplier, uint64_t reset_token, bool queried, uint32_t frames, int result) {
    if (!queried) { ++status_failures; return false; }
    if (frames) {
      ++real;
      generated += frames - 1;
      if (result >= 0) multiplier.PresentAcknowledged(reset_token);
    }
    if (result != 0) { ++skipped; last_skip = result; }
    return result < 0;
  }
};

}  // namespace mcla::gpu

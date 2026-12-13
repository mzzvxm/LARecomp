#pragma once

#include <cstdint>

namespace mcla::gpu {

struct DisplayRefreshRate {
  uint32_t numerator = 0;
  uint32_t denominator = 1;
};

struct DisplayRefreshSnapshot {
  uintptr_t monitor = 0;
  uint32_t hz = 0;
};

// Only re-read the rational rate when the inexpensive display snapshot changes.
class DisplayRefreshCache {
 public:
  template <typename ReadRate>
  DisplayRefreshRate Poll(DisplayRefreshSnapshot snapshot, ReadRate read_rate) {
    if (!valid_ || snapshot.monitor != snapshot_.monitor || snapshot.hz != snapshot_.hz) {
      rate_ = read_rate();
      snapshot_ = snapshot;
      valid_ = true;
    }
    return rate_;
  }
  void Reset() { valid_ = false; }

 private:
  bool valid_ = false;
  DisplayRefreshSnapshot snapshot_{};
  DisplayRefreshRate rate_{};
};

}  // namespace mcla::gpu

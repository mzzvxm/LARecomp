#pragma once

#include <atomic>
#include <cstdint>

namespace mcla::gpu::nrd_sun {
inline bool SurveyReady(bool busy, bool sigma, uint64_t frame, uint64_t next) {
  return !busy && (sigma || frame >= next);
}
inline uint64_t CountOverBound(std::atomic<uint64_t>& count, float excess) {
  return excess > 0.0f ? count.fetch_add(1) + 1 : count.load();
}
}

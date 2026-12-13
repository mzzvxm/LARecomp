#pragma once

#include <cstdint>

namespace mcla::gpu::readable_page {

// Direct-mapped frame cache, keyed by the full page and frame generation.
inline constexpr uint32_t Slot(uint32_t page) { return (page * 2654435761u) >> 21; }

// The caller has already checked the range and cache eligibility.
inline bool Contains(const uint64_t* slots, uint64_t generation, uint32_t first, uint32_t last) {
  if (first == last) return slots[Slot(first)] == (generation | first);
  for (uint32_t page = first; page <= last; ++page) {
    if (slots[Slot(page)] != (generation | page)) return false;
  }
  return true;
}

}  // namespace mcla::gpu::readable_page

#pragma once

#include <cstdint>

namespace mcla::native_gfx {

struct DrawSlice {
  uint32_t start;  // relative element offset (add to StartIndex / StartVertex)
  uint32_t count;
};

// Packet counts are 16 bits. Split large draws at primitive boundaries,
// keeping strip continuity and even winding. A fan carries the previous
// two elements across the cut, so its original center isn't preserved.
// Unsupported large draws are returned intact with valid() false.
class DrawSlicer {
 public:
  DrawSlicer(uint32_t prim_type, uint32_t element_count);

  bool Next(DrawSlice& out);
  bool valid() const { return valid_; }

 private:
  uint32_t remaining_;
  uint32_t start_ = 0;
  uint32_t slice_len_;
  uint32_t rewind_;
  bool valid_;
  bool done_ = false;
};

}  // namespace mcla::native_gfx

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "draw_slicing.h"

namespace mcla::native_gfx {

DrawSlicer::DrawSlicer(uint32_t prim_type, uint32_t element_count)
    : remaining_(element_count), rewind_(0), valid_(true) {
  uint32_t width = 1;
  switch (prim_type & 0xF) {
    case 1:   // points
    case 12:  // loops close within each packet
      break;
    case 2: width = 2; break;  // line list
    case 4:  // triangle list
    case 8:  // rectangles supply three corners
      width = 3;
      break;
    case 13: width = 4; break;  // quad list
    case 3: rewind_ = 1; break;  // line strip
    case 5:  // fan
    case 6:  // triangle strip
      rewind_ = 2;
      break;
    default:
      valid_ = element_count <= UINT16_MAX;
      slice_len_ = element_count;
      return;
  }
  const uint32_t pair = 2 * width;
  slice_len_ = UINT16_MAX - UINT16_MAX % pair;
}

bool DrawSlicer::Next(DrawSlice& out) {
  if (done_ || remaining_ == 0) {
    return false;
  }
  const uint32_t len = remaining_ > 0xFFFFu ? slice_len_ : remaining_;
  out.start = start_;
  out.count = len;
  if (len == remaining_) {
    done_ = true;
  } else {
    remaining_ = remaining_ - (len - rewind_);
    start_ += len - rewind_;
  }
  return true;
}

}  // namespace mcla::native_gfx

#endif // REXGLUE_HAS_XEO3_TARGET

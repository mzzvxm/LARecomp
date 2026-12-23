#pragma once
// What the clouds' temporal resolve (hlsl/clouds_resolve_cs.hlsl) is given to find a cloud in
// its history, and how often the pass may be recorded.

#include <cstdint>

#include "temporal_camera.h"

namespace mcla::gpu::clouds {

// True for the first call in `frame` (frames count from 1). The constants live in one buffer per
// frame slot, so only one recording of a frame may write them.
inline bool FirstCopyOfFrame(uint64_t& recorded_frame, uint64_t frame) {
  if (recorded_frame == frame) return false;
  recorded_frame = frame;
  return true;
}

// The previous frame's world-to-clip matrix (row vector, v * M) with this frame's camera
// position folded into row 3 in double, so that the shader projects ray * distance directly.
inline void CameraRelativePrevVp(const temporal::Mat4& prev_vp, const double position[3],
                                 float out[4][4]) {
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 4; ++c) out[r][c] = float(prev_vp.m[r][c]);
  }
  for (int c = 0; c < 4; ++c) {
    out[3][c] = float(position[0] * prev_vp.m[0][c] + position[1] * prev_vp.m[1][c] +
                      position[2] * prev_vp.m[2][c] + prev_vp.m[3][c]);
  }
}

}  // namespace mcla::gpu::clouds

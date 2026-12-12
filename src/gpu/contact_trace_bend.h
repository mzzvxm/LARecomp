#pragma once

#include <array>

namespace mcla::gpu::contact_bend {

// The light points toward the sun in the renderer's +Z-forward view space.
// The camera matrix uses -Z-forward row vectors and the stored depth is
// reversed from the matrix's NDC depth. A directional light has position w=0.
inline std::array<float, 4> ProjectLight(const float light[3], const double projection[4][4]) {
  const double direction[3] = {light[0], light[1], -light[2]};
  double clip[4] = {};
  for (int column = 0; column < 4; ++column) {
    for (int row = 0; row < 3; ++row) clip[column] += direction[row] * projection[row][column];
  }
  return {float(clip[0]), float(clip[1]), float(clip[3] - clip[2]), float(clip[3])};
}

}  // namespace mcla::gpu::contact_bend

#pragma once

// The volume normally uses the lens from the previous frame's motion-blur anchor.
// The pause transition can read this frame's lens from the geometry before the depth copy.

#include <optional>
#include <span>

#include "local_shadow_rules.h"
#include "volumetrics_types.h"

namespace mcla::gpu::volumetrics {

enum class CameraPath { kNone, kPrevious, kDraw };

constexpr CameraPath ChooseCamera(bool previous_usable, bool pause_transition, bool draw_valid) {
  if (previous_usable) return CameraPath::kPrevious;
  return pause_transition && draw_valid ? CameraPath::kDraw : CameraPath::kNone;
}

struct DrawCamera {
  temporal::Mat4 view_inverse;
  temporal::Mat4 projection;
  VolCamera volume;
  double near_plane = 0.0;
};

inline std::optional<DrawCamera> ReadDrawCamera(std::span<const float, 64> bank) {
  const auto camera = local_shadow::DeriveCamera(bank.data());
  if (!camera.valid || !camera.right_handed) return std::nullopt;
  DrawCamera out;
  out.view_inverse = local_shadow::BankMatrix(bank.data(), local_shadow::kViewInverseRegister);
  out.projection = temporal::Mul(out.view_inverse, camera.view_projection);
  const auto& p = out.projection.m;
  const double near_m = p[3][2] / p[2][2];
  const double far_m = (p[3][3] - p[3][2]) / (p[2][3] - p[2][2]);
  if (!(p[0][0] > 0 && p[1][1] > 0 && p[2][3] < 0 && near_m > 0 && far_m > near_m && std::isfinite(far_m))) {
    return std::nullopt;
  }
  out.near_plane = near_m;
  out.volume.tan_x = float(1.0 / p[0][0]);
  out.volume.tan_y = float(1.0 / p[1][1]);
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      double dot = 0;
      for (int k = 0; k < 3; ++k) dot += out.view_inverse.m[i][k] * out.view_inverse.m[j][k];
      if (std::fabs(dot - double(i == j)) > 0.02) return std::nullopt;
    }
    out.volume.pos[i] = float(camera.eye[i]);
    out.volume.forward[i] = float(camera.forward[i]);
    out.volume.right[i] = float(out.view_inverse.m[0][i]);
    out.volume.up[i] = float(out.view_inverse.m[1][i]);
  }
  return out;
}

inline bool SameDrawCamera(const DrawCamera& a, const DrawCamera& b) {
  return temporal::MaxAbsDiff(a.view_inverse, b.view_inverse) <= 5e-4 &&
         temporal::MaxAbsDiff(a.projection, b.projection) <= 1e-3;
}

}  // namespace mcla::gpu::volumetrics

#pragma once
// The rules of the vehicles' motion that need no renderer and no game (vehicle_motion.h reads the game's constants and applies them):
// when a slot is a rigid transform, and what the player's car takes in a frame whose own slot has none. vehicle_motion_test.cpp checks both.

#include <cmath>
#include <cstdint>

#include "temporal_math.h"

namespace mcla::gpu::temporal {

// The slots the anchor's shader can address: IDs 0 (the world) to 23. The shader's next constant,
// the frame size at c165, is the register after them.
inline constexpr uint32_t kVehicleIds = 24;

// The vehicles' own motion of one frame, in world coordinates: T_k = c(69 + 4 k) * inverse(c69), row
// vectors, takes the world position of a point of vehicle k in this frame to its world position one
// frame ago (a rigid transform). Bit k (1 to 23) of `valid` says that world[k] is usable.
struct VehicleMotion {
  uint32_t valid = 0;
  Mat4 world[kVehicleIds];
};

// How far a slot may be from a rigid transform. Both matrices reach us in float32, with a translation that grows with the distance from the
// map's origin, so the rounding in c(69 + 4 ID) * inverse(c69) grows with it too. Largest error of a real car measured: 4e-4 in the first
// census, 1.6e-3 up to 2 km out, 2.9e-3 between 2 and 2.5 km, 3.5e-3 between 2.5 and 3 km. The limit used to be 2e-3, which dropped the player's own car in about one
// frame in twenty out there, and that frame's cockpit moved with the road. The garbage a slot holds for a car placed in that frame is in the
// last column, 27.6 at the smallest seen (33 in the census).
inline constexpr double kRigidTolerance = 5e-2;

// A rigid transform of row vectors has a rotation block with orthonormal rows and determinant 1, and (0, 0, 0, 1) as its last column.
// These are the three distances from that.
inline void RigidErrors(const Mat4& t, double* last_out, double* orthonormal_out, double* determinant_out) {
  double last = std::fabs(t.m[3][3] - 1.0);
  for (int r = 0; r < 3; ++r) {
    last = std::fmax(last, std::fabs(t.m[r][3]));
  }
  double orthonormal = 0.0;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      double dot = 0.0;
      for (int k = 0; k < 3; ++k) {
        dot += t.m[i][k] * t.m[j][k];
      }
      orthonormal = std::fmax(orthonormal, std::fabs(dot - (i == j ? 1.0 : 0.0)));
    }
  }
  const double determinant =
      t.m[0][0] * (t.m[1][1] * t.m[2][2] - t.m[1][2] * t.m[2][1]) -
      t.m[0][1] * (t.m[1][0] * t.m[2][2] - t.m[1][2] * t.m[2][0]) +
      t.m[0][2] * (t.m[1][0] * t.m[2][1] - t.m[1][1] * t.m[2][0]);
  *last_out = last;
  *orthonormal_out = orthonormal;
  *determinant_out = std::fabs(determinant - 1.0);
}

// A result that is not finite is not rigid: every comparison fails on a NaN.
inline bool IsRigid(const Mat4& t) {
  double last, orthonormal, determinant;
  RigidErrors(t, &last, &orthonormal, &determinant);
  return last <= kRigidTolerance && orthonormal <= kRigidTolerance && determinant <= kRigidTolerance;
}

// The player's car in one frame: its body's stencil ID (0: not known) and every ID that is part of it (bit k: ID k).
struct PlayerCar {
  uint64_t frame = 0;
  uint32_t id = 0;
  uint32_t ids = 0;
};

// The player's last motion that came from the game's own slot.
struct PlayerHold {
  bool have = false;
  uint64_t frame = 0;
  Mat4 world;
};

// The player's car must not fall back to the camera's motion for a single frame: the cockpit would be drawn moving with the road in that
// frame, and in the frame generated from it. When one of its IDs was asked for and has no motion, and the body had one in the frame right
// before, it keeps that one. One frame only: a kept motion is never kept again. Returns whether it did.
inline bool HoldPlayerMotion(const PlayerCar& car, uint32_t asked, VehicleMotion* motion, PlayerHold* hold) {
  const uint32_t all = ((1u << kVehicleIds) - 1u) & ~1u;
  const uint32_t missing = car.ids & asked & all & ~motion->valid;
  bool held = false;
  if (missing != 0 && hold->have && hold->frame + 1 == car.frame) {
    for (uint32_t k = 1; k < kVehicleIds; ++k) {
      if (missing & (1u << k)) {
        motion->world[k] = hold->world;
        motion->valid |= 1u << k;
        held = true;
      }
    }
  }
  if (car.id != 0 && car.id < kVehicleIds && (motion->valid & (1u << car.id)) && !(missing & (1u << car.id))) {
    *hold = {true, car.frame, motion->world[car.id]};
  }
  return held;
}

}  // namespace mcla::gpu::temporal

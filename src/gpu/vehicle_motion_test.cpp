// Check of the vehicles' motion rules (vehicle_motion_rules.h). A program of its own: no renderer, no ReXGlue, no GPU; exits 0 when every
// check holds.
//
//   cmake --build <build dir> --target larecomp_vehicle_motion_test     (src/gpu/CMakeLists.txt)

#include <cstdint>
#include <cstdio>

#include "vehicle_motion_rules.h"

using namespace mcla::gpu::temporal;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what);
  }
}

Mat4 Moved(double x) {
  Mat4 m = Identity();
  m.m[3][0] = x;
  return m;
}

// The largest errors measured in the game, as a slot that far from rigid.
void RigidChecks() {
  Check(IsRigid(Identity()) && IsRigid(Moved(4000.0)), "a rigid transform is rigid, wherever it moves to");
  for (const double e : {4e-4, 1.6e-3, 2.4e-3, 3.5e-3}) {
    Mat4 m = Moved(1.0);
    m.m[0][1] = e;
    Check(IsRigid(m), "float32 rounding of a real car's slot, the rotation block (measured up to 3.5e-3, 3 km from the origin)");
    m = Moved(1.0);
    m.m[0][3] = e;
    Check(IsRigid(m), "... and the last column");
  }
  Mat4 garbage = Moved(7e8);
  garbage.m[0][3] = 27.6;
  Check(!IsRigid(garbage), "the slot of a car placed this frame (last column 27.6, the smallest seen) is not rigid");
  Mat4 scaled = Identity();
  scaled.m[0][0] = 1.1;
  Check(!IsRigid(scaled), "a scale is not rigid");
}

void HoldChecks() {
  const uint32_t asked = 0b1110;  // IDs 1 to 3
  PlayerHold hold;
  const auto frame = [&](uint64_t n, uint32_t valid, double x, PlayerCar car, VehicleMotion* out) {
    car.frame = n;
    out->valid = valid;
    for (uint32_t k = 1; k < kVehicleIds; ++k) out->world[k] = Moved(x);
    return HoldPlayerMotion(car, asked, out, &hold);
  };
  VehicleMotion m;
  const PlayerCar car{0, 1, 0b0110};  // body 1, a wheel proxy 2
  Check(!frame(10, 0b1000, 0.0, car, &m) && !hold.have && m.valid == 0b1000, "nothing to keep before the car ever had a motion");
  Check(!frame(11, 0b1110, 5.0, car, &m), "a frame with the slot takes it");
  Check(frame(12, 0b1000, 9.0, car, &m) && m.valid == 0b1110 && m.world[1].m[3][0] == 5.0 && m.world[2].m[3][0] == 5.0,
        "a frame without it keeps the frame before's motion, for the body and its wheels");
  Check(m.world[3].m[3][0] == 9.0, "another car keeps its own");
  Check(!frame(13, 0b1000, 9.0, car, &m) && m.valid == 0b1000, "one frame only: a kept motion is not kept again");
  frame(14, 0b1110, 6.0, car, &m);
  Check(!frame(16, 0b1000, 9.0, car, &m) && m.valid == 0b1000, "a motion from two frames ago is not used");
  frame(17, 0b1110, 6.0, car, &m);
  const PlayerCar moved_id{0, 3, 0b1000};  // the game hands the IDs out per frame
  Check(frame(18, 0b0010, 9.0, moved_id, &m) && m.world[3].m[3][0] == 6.0, "the car keeps its motion under another ID");
  const PlayerCar unknown{0, 0, 0};
  frame(19, 0b1110, 6.0, car, &m);
  Check(!frame(20, 0b1000, 9.0, unknown, &m) && m.valid == 0b1000, "an unknown car takes nothing");
}

}  // namespace

int main() {
  RigidChecks();
  HoldChecks();
  std::printf("vehicle_motion_test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}

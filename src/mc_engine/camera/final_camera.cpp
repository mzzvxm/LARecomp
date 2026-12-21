#ifndef REXGLUE_HAS_XEO3_TARGET
// The final camera's latest pose: see final_camera.h.

#include "final_camera.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>

#include "camera_look.h"
#include "larecomp_guest.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/modloader/features/mod_rig.h"
#include "native_gfx/guest/guest_resources.h"
#include "player_car_view_rules.h"
#include "settings/immortal.h"

namespace mc::final_camera {

namespace {

struct State {
  std::mutex mutex;
  Pose pose;
  std::chrono::steady_clock::time_point at;
  bool valid = false;
};

State& S() {
  static State& state = larecomp::Leak<State>();
  return state;
}

constexpr uint32_t kPlayerVehicle = 0x8288DCF8;
constexpr uint32_t kFrame = 0x827D752C;
std::atomic<uint64_t> g_player_view{0};

bool Readable(uint32_t address, uint32_t size) {
  return address && mcla::native_gfx::IsGuestRangeReadable(address, size);
}

uint32_t Pointer(const uint8_t* base, uint32_t address) {
  return Readable(address, 4) ? ReadGuestU32(base, address) : 0;
}

uint16_t Half(const uint8_t* base, uint32_t address) {
  return uint16_t((uint16_t(base[address]) << 8) | base[address + 1]);
}

// sub_8255B9A8 gets the physics bound. The composite's first child is the
// chassis, in the car's local axes, as used by the car deformation code.
uint32_t ChassisBound(const uint8_t* base, uint32_t entity) {
  const uint32_t instance = Pointer(base, entity + 8);
  const uint32_t archetype = Pointer(base, instance + 4);
  const uint32_t archetype_data = Pointer(base, archetype + 28);
  const uint32_t physics_data = Pointer(base, archetype_data + 4);
  uint32_t bound = Pointer(base, physics_data + 12);
  if (!Readable(bound, 132)) return 0;
  if (base[bound + 4] == 12) bound = Pointer(base, ReadGuestU32(base, bound + 128));
  return Readable(bound, 208) && base[bound + 4] == 4 ? bound : 0;
}

bool InsidePlayerCabin(const uint8_t* base, const float* eye) {
  const uint32_t vehicle = ReadGuestU32(base, kPlayerVehicle);
  const uint32_t entity = Pointer(base, vehicle + 20);
  const uint32_t pose = entity + 144;
  if (!Readable(pose, 64)) return false;

  CarPoint local_eye{};
  for (uint32_t axis = 0; axis < 3; ++axis) {
    for (uint32_t i = 0; i < 3; ++i) {
      local_eye[axis] += (eye[i] - ReadGuestF32(base, pose + 48 + 4 * i)) *
                         ReadGuestF32(base, pose + 16 * axis + 4 * i);
    }
  }

  const uint32_t bound = ChassisBound(base, entity);
  if (!bound) return false;
  double lo[3], hi[3];
  for (uint32_t i = 0; i < 3; ++i) {
    hi[i] = ReadGuestF32(base, bound + 16 + 4 * i);
    lo[i] = ReadGuestF32(base, bound + 32 + 4 * i);
    if (!std::isfinite(hi[i]) || !std::isfinite(lo[i]) || hi[i] <= lo[i]) return false;
  }
  if (!(mcla::gpu::gi_cabin::InteriorWeight(local_eye.data(), lo, hi) > 0.0f)) return false;

  // The chassis triangle mesh refines the body-box check at the windshield
  // and rear glass. sub_8259FF88 reads the same vertex and polygon arrays.
  const uint32_t polygons = ReadGuestU32(base, bound + 140);
  const uint32_t polygon_count = ReadGuestU32(base, bound + 204);
  const uint32_t vertex_count = ReadGuestU32(base, bound + 200);
  const uint32_t floats = ReadGuestU32(base, bound + 128);
  const uint32_t vertices = floats ? floats : ReadGuestU32(base, bound + 176);
  const uint32_t stride = floats ? 16 : 6;
  constexpr uint32_t kMaxChassisElements = 4096;
  if (polygon_count > kMaxChassisElements || vertex_count > kMaxChassisElements ||
      polygon_count == 0 || vertex_count == 0 ||
      !Readable(polygons, 16 * polygon_count) || !Readable(vertices, stride * vertex_count)) return false;

  const auto vertex = [&](uint32_t index) {
    CarPoint point;
    for (uint32_t i = 0; i < 3; ++i) {
      if (floats) {
        point[i] = ReadGuestF32(base, vertices + 16 * index + 4 * i);
      } else {
        const int16_t coord = static_cast<int16_t>(Half(base, vertices + 6 * index + 2 * i));
        point[i] = coord * ReadGuestF32(base, bound + 144 + 4 * i) + ReadGuestF32(base, bound + 160 + 4 * i);
      }
    }
    return point;
  };
  for (uint32_t i = 0; i < polygon_count; ++i) {
    const uint32_t polygon = polygons + 16 * i;
    const uint16_t a = Half(base, polygon + 4), b = Half(base, polygon + 6), c = Half(base, polygon + 8);
    if (a >= vertex_count || b >= vertex_count || c >= vertex_count) continue;
    const float surface = ChassisFaceHeight(local_eye, vertex(a), vertex(b), vertex(c));
    if (IsUnderCabinRoof(local_eye, hi[1], surface)) return true;
  }
  return false;
}

}  // namespace

void Publish(const Pose& pose) {
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.pose = pose;
  s.at = std::chrono::steady_clock::now();
  s.valid = true;
}

bool Latest(Pose* pose, double* age_seconds) {
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (!s.valid) return false;
  *pose = s.pose;
  *age_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - s.at).count();
  return true;
}

bool PlayerCarWorld(const uint8_t* base, float right[3], float up[3], float back[3], float pos[3]) {
  if (!base || !Readable(kPlayerVehicle, 4)) return false;
  const uint32_t vehicle = ReadGuestU32(base, kPlayerVehicle);
  if (!vehicle) return false;
  const uint32_t entity = Pointer(base, vehicle + 20);
  if (!entity) return false;
  const uint32_t pose = entity + 144;
  if (!Readable(pose, 64)) return false;
  float rows[4][3];
  for (uint32_t r = 0; r < 4; ++r) {
    for (uint32_t i = 0; i < 3; ++i) rows[r][i] = ReadGuestF32(base, pose + 16 * r + 4 * i);
  }
  for (uint32_t r = 0; r < 3; ++r) {
    const float len = std::sqrt(rows[r][0] * rows[r][0] + rows[r][1] * rows[r][1] + rows[r][2] * rows[r][2]);
    if (!std::isfinite(len) || len < 0.5f || len > 1.5f) return false;
  }
  for (uint32_t i = 0; i < 3; ++i) {
    if (!std::isfinite(rows[3][i])) return false;
  }
  for (uint32_t i = 0; i < 3; ++i) {
    right[i] = rows[0][i];
    up[i] = rows[1][i];
    back[i] = rows[2][i];
    pos[i] = rows[3][i];
  }
  return true;
}

void PublishPlayerCarView(const uint8_t* base, const float* eye) {
  if (!base || !eye) {
    g_player_view.store(0, std::memory_order_relaxed);
    return;
  }
  const auto view = InsidePlayerCabin(base, eye) ? PlayerCarView::kCabin : PlayerCarView::kExterior;
  const uint64_t frame = ReadGuestU32(base, kFrame);
  g_player_view.store((frame << 8) | uint8_t(view), std::memory_order_relaxed);
}

PlayerCarView CurrentPlayerCarView() {
  const uint64_t view = g_player_view.load(std::memory_order_relaxed);
  if (!view) return PlayerCarView::kGame;
  const auto* base = larecomp::guest::Membase();
  // The frame tick can ask before the camera has published for this update.
  if (!base || ReadGuestU32(base, kFrame) - uint32_t(view >> 8) > 1) return PlayerCarView::kGame;
  return static_cast<PlayerCarView>(uint8_t(view));
}

bool PlayerCarCabin() {
  const PlayerCarView view = CurrentPlayerCarView();
  return IsPlayerCarCabin(view, view == PlayerCarView::kGame ? CurrentCameraRig() : -1);
}

}  // namespace mc::final_camera

REX_EXTERN(__imp__rex_sub_8235CA60);
REX_EXTERN(__imp__rex_sub_8239FE08);

extern "C" REX_FUNC(rex_sub_8235CA60) {
  const uint32_t vehicle = ctx.r3.u32;
  __imp__rex_sub_8235CA60(ctx, base);
  // After the game's copy: the rig poses the render's matrices, which this call has just refilled.
  mc::modrig::PoseCar(vehicle, base);
  const auto view = mc::final_camera::CurrentPlayerCarView();
  if (view == mc::final_camera::PlayerCarView::kGame ||
      vehicle != ReadGuestU32(base, mc::final_camera::kPlayerVehicle)) return;

  // The game copies visibility and the cockpit part flag into +120/+123
  // for rendering. Its update-side flags remain in +118/+122.
  const bool cabin = view == mc::final_camera::PlayerCarView::kCabin;
  base[vehicle + 120] = 0;
  base[vehicle + 121] = cabin ? 1 : 3;
  base[vehicle + 123] = cabin ? 1 : 0;
}

extern "C" REX_FUNC(rex_sub_8239FE08) {
  const uint32_t driver = ctx.r3.u32;
  __imp__rex_sub_8239FE08(ctx, base);
  const auto view = mc::final_camera::CurrentPlayerCarView();
  if (view == mc::final_camera::PlayerCarView::kGame) return;
  const uint32_t vehicle = ReadGuestU32(base, mc::final_camera::kPlayerVehicle);
  const uint32_t entity = mc::final_camera::Pointer(base, vehicle + 20);
  const uint32_t racer = mc::final_camera::Pointer(base, entity + 128);
  if (!racer || ReadGuestU32(base, driver + 96) != racer) return;

  // The driver's render flags select the full character or just the hands.
  const bool cabin = view == mc::final_camera::PlayerCarView::kCabin;
  base[driver + 145] = !cabin;
  base[driver + 147] = cabin;
}
#endif  // REXGLUE_HAS_XEO3_TARGET

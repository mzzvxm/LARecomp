#pragma once
// ===========================================================================
// MCLA GPU renderer -- the occlusion's use of the G-buffer's normal plane: the rules and the C++ twin of hlsl/ao_gbuffer_normal.hlsli
// ===========================================================================
// Ambient occlusion (ao.cpp, hlsl/ao_*), bounce light and contact shadows work in
// view space and took the surface's normal from the depth's neighbours (hlsl/ao_common.hlsli AoNormalFromImage) in each of their passes. Where a pixel has a normal in RT1
// (gbuffer_types.h: the WORLD normal, octahedral, 0 = no data) they read that: the edges are the surface's own (a depth edge no longer bends the normal across it), and a pass
// loads one texel in place of four depth samples and the cross product. Everywhere else, and when the G-buffer is off for a frame, the depth's way is exactly what it was.
//
// HOW (ao.cpp, hlsl/ao_normal_ps.hlsl): one pass after the depth chain makes a NORMAL IMAGE, R16G16_UNORM at the traced size, the unit VIEW-space normal of every pixel, octahedral
// (hlsl/gbuffer_common.hlsli GbOctEncode): RT1's texel turned into view space where it has one that faces the camera, the depth's normal where it does not. Every pass that took
// the depth's normal reads the image instead (a bindless slot in a field the pass does not otherwise use; 0 is "no image": the pass reconstructs as before, so a frame without the
// G-buffer, or with mcla_gpu_ao_gbuffer_normals off, is the plain passes to the bit). The contact shadows keep the picture's size beside a half size occlusion (ao_size.h): they
// get a full size image of their own. The bounce light's facing test reads the image at the SAMPLE's pixel in place of the depth one texel further along the slice.
//
// This file: the numbers and the pure decisions (the camera's rows, the choice of the texel at half size, the depth's low bits, when a frame uses the plane, what the frame asks the
// G-buffer for, the image sizes and the slot packing), all in plain C++ so that ao_gbuffer_test.cpp can run them and can compare the shared .hlsli with them.
//
// Threading: pure functions.
// ===========================================================================

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "gbuffer_rules.h"
#include "gbuffer_types.h"
#include "local_shadow_rules.h"
#include "temporal_camera.h"

namespace mcla::gpu::ao_gbuffer {

inline constexpr uint32_t kApplyMaterialFlag = 1u << 15;
// Set in the apply's slots.w above the depth image's slot: the bounce light there takes the depth's normal while the rest of the pass takes the plane's.
inline constexpr uint32_t kApplyBounceDepthNormalFlag = 1u << 15;

namespace gb = mcla::gpu::gbuffer;

// ---------------------------------------------------------------------------
// the numbers (hlsl/ao_gbuffer_normal.hlsli: the test compares them)
// ---------------------------------------------------------------------------

// The least cosine between a G-buffer normal and the direction to the camera that is taken, and the cosine a normal below 0.05 is moved to.
inline constexpr float kRejectFacing = -0.25f;
inline constexpr float kMinFacing = 0.05f;
// The least cosine between a G-buffer normal and the depth's own normal at a pixel for the G-buffer's to be taken (31.8 degrees): under it the plane's texel is the normal of another
// surface (a blended pane that writes depth clears the plane where it writes; a frame that did not carry its clear, or a depth written by a draw whose surface is another's, keeps
// the normal of what is behind it) and the pixel takes the depth's, as the game view always has.
inline constexpr float kAgreeCos = 0.85f;

// The camera's rotation of the frame, to be taken from the vertex constants (this frame's own view inverse) or from the last frame's camera; where the two are not the same and the
// vertex constants are not known to hold the camera (ao.cpp vs_pose_trusted_), the frame cannot tell a turn from a constant that is not the camera, and the frame takes no G-buffer
// normals. The difference of the two rotations, the largest entry of the 3 x 3 (the camera's position, which moves with the car, is not in it): 0.05 is a turn of 3 degrees
// (sin 3 degrees = 0.052).
inline constexpr double kPoseStaleDifference = 0.05;
// The largest difference between an entry of the rotation parts (rows and columns 0 to 2) of two view inverses.
inline double RotationDifference(const double a[4][4], const double b[4][4]) {
  double worst = 0.0;
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      worst = std::fmax(worst, std::fabs(a[r][c] - b[r][c]));
    }
  }
  return worst;
}

// The normal image goes back to the heap after this many frames that did not use it (a cutscene, the pause, a switch of the setting: not made again for each).
inline constexpr uint32_t kReleaseAfterFrames = 60;

// The format of the normal image: two 16 bit unorm channels, the octahedral code (4 bytes a pixel).
inline constexpr uint32_t kNormalImageBytesPerPixel = 4;

// ---------------------------------------------------------------------------
// the camera's rows
// ---------------------------------------------------------------------------

// What the normal pass turns a world direction into view space with: the camera's right, up and forward in world space. A row is a float4 for the push block's rows (w 0).
struct Rows {
  float x[4] = {1.0f, 0.0f, 0.0f, 0.0f};
  float y[4] = {0.0f, 1.0f, 0.0f, 0.0f};
  float z[4] = {0.0f, 0.0f, 1.0f, 0.0f};
};

// The game's view inverse (the matrix of constants c12-c15: row vectors, so row 0 is the camera's right in world space, row 1 its up and row 2 its BACK: the game's view space looks
// along -z) as the rows of this renderer's view space, which looks along +z (hlsl/ao_common.hlsli): x right, y up, z forward. Exactly what ao.cpp FillPush does to the sun's
// direction (view[j] = dir . row j, then z negated). False when an entry is not finite or a row is not a unit axis (the matrix is not a camera's).
inline bool RowsFromViewInverse(const double m[4][4], Rows* out) {
  for (int r = 0; r < 3; ++r) {
    double length_squared = 0.0;
    for (int c = 0; c < 3; ++c) {
      if (!std::isfinite(m[r][c])) {
        return false;
      }
      length_squared += m[r][c] * m[r][c];
    }
    const double length = std::sqrt(length_squared);
    if (!(length > 0.98 && length < 1.02)) {
      return false;
    }
  }
  for (int c = 0; c < 3; ++c) {
    out->x[c] = float(m[0][c]);
    out->y[c] = float(m[1][c]);
    out->z[c] = float(-m[2][c]);
  }
  out->x[3] = out->y[3] = out->z[3] = 0.0f;
  return true;
}

// Cameras read from main depth-writing draws, keyed by guest frame and sample count.
// The draw's model transform cancels out of world-to-clip, leaving the lens and pose
// that produced the depth the trigger will read.
class TriggerCameras {
 public:
  const temporal::Camera* Find(uint64_t frame, uint32_t samples) const {
    if (samples != 1 && samples != 2 && samples != 4) return nullptr;
    const auto& camera = cameras_[samples - 1];
    return camera.fov_y > 0.0 && camera.frame == frame ? &camera : nullptr;
  }

  bool NeedsObservation(uint64_t frame, uint32_t samples, const float* inverse) const {
    const auto* camera = Find(frame, samples);
    if (!camera) return true;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        if (camera->view_inverse.m[r][c] != inverse[r * 4 + c]) return true;
      }
    }
    return false;
  }

  bool ViewInverse(uint64_t frame, uint32_t samples, float out[16]) const {
    const auto* camera = Find(frame, samples);
    if (!camera) return false;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        out[r * 4 + c] = float(camera->view_inverse.m[r][c]);
      }
    }
    return true;
  }

  void Observe(uint64_t frame, uint32_t samples, const float* bank) {
    const auto derived = local_shadow::DeriveCamera(bank);
    if (!derived.valid || !derived.right_handed) {
      return;
    }
    temporal::Camera camera;
    camera.view_inverse = local_shadow::BankMatrix(bank, local_shadow::kViewInverseRegister);
    Rows rows;
    if (!RowsFromViewInverse(camera.view_inverse.m, &rows) ||
        !temporal::Inverse(camera.view_inverse, &camera.view)) {
      return;
    }
    camera.frame = frame;
    camera.view_projection = derived.view_projection;
    camera.view_projection_inverse = derived.view_projection_inverse;
    camera.projection = temporal::Mul(camera.view_inverse, camera.view_projection);
    const auto& p = camera.projection.m;
    camera.near_plane = p[3][2] / p[2][2];
    camera.far_plane = (p[3][3] - p[3][2]) / (p[2][3] - p[2][2]);
    if (!(p[0][0] > 0.0 && p[1][1] > 0.0 && p[2][3] < 0.0 &&
          camera.near_plane > 0.0 && camera.far_plane > camera.near_plane &&
          std::isfinite(camera.far_plane))) {
      return;
    }
    camera.fov_y = 2.0 * std::atan(1.0 / p[1][1]);
    camera.aspect = p[1][1] / p[0][0];
    for (int axis = 0; axis < 3; ++axis) {
      camera.right[axis] = camera.view_inverse.m[0][axis];
      camera.up[axis] = camera.view_inverse.m[1][axis];
      camera.forward[axis] = -camera.view_inverse.m[2][axis];
      camera.position[axis] = camera.view_inverse.m[3][axis];
    }
    cameras_[samples - 1] = camera;
  }

 private:
  // MainMatch reports 1, 2, or 4 samples.
  std::array<temporal::Camera, 4> cameras_{};
};

// The rows' choice of the frame: the vertex constants' view inverse when they are trusted (the frame's own camera), else the last frame's camera, which is this frame's
// when the camera does not move; an untrusted bank that differs from the last frame's camera by more than kPoseStaleDifference leaves no answer (kCameraStale).
enum class Camera : uint8_t {
  kNone,           // no camera of this kind of view yet
  kVertexBank,     // the frame's own, from the vertex constants (trusted)
  kPrevious,       // the last frame's camera
  kStale,          // the bank may hold a camera that turned (untrusted and different): no rows
};
struct CameraFacts {
  bool have_previous = false;       // the last frame's camera of this kind of view exists
  bool bank_present = false;        // a main view colour draw carried view inverse constants this frame
  bool bank_trusted = false;        // they have matched the anchor's camera in a frame the camera moved in
  bool bank_sane = false;           // they are a camera's matrix (RowsFromViewInverse accepts them)
  double bank_difference = 0.0;     // RotationDifference(bank, the last frame's view inverse)
};
constexpr Camera ChooseCamera(const CameraFacts& f) {
  if (f.bank_present && f.bank_trusted && f.bank_sane) {
    return Camera::kVertexBank;
  }
  if (!f.have_previous) {
    return Camera::kNone;
  }
  if (f.bank_present && f.bank_sane && !f.bank_trusted && f.bank_difference > kPoseStaleDifference) {
    return Camera::kStale;
  }
  return Camera::kPrevious;
}

// ---------------------------------------------------------------------------
// the normal of a pixel (the twin of AoGbToView / AoGbViewNormal)
// ---------------------------------------------------------------------------

inline gb::Vec3 ToView(gb::Vec3 world, const Rows& rows) {
  const gb::Vec3 x{rows.x[0], rows.x[1], rows.x[2]};
  const gb::Vec3 y{rows.y[0], rows.y[1], rows.y[2]};
  const gb::Vec3 z{rows.z[0], rows.z[1], rows.z[2]};
  return {gb::Dot(world, x), gb::Dot(world, y), gb::Dot(world, z)};
}

struct Pick {
  bool taken = false;
  gb::Vec3 normal;
};
// What a pixel at view position `pc` takes from the RT1 texel `rt1` (as a load of the plane returns it: texel / 65535). Not taken: no data, or a normal that faces away from the
// camera by more than kRejectFacing.
inline Pick PickViewNormal(gb::Vec2 rt1, gb::Vec3 pc, const Rows& rows) {
  Pick pick;
  if (!(rt1.x > 0.0f || rt1.y > 0.0f)) {
    return pick;
  }
  gb::Vec3 n = ToView(gb::OctDecode(rt1), rows);
  const gb::Vec3 to_camera = pc * (-1.0f / std::sqrt(gb::Dot(pc, pc)));
  const float facing = gb::Dot(n, to_camera);
  if (!(facing >= kRejectFacing)) {
    return pick;
  }
  if (facing < kMinFacing) {
    n = n + to_camera * (kMinFacing - facing);
    n = n * (1.0f / std::sqrt(gb::Dot(n, n)));
  }
  pick.taken = true;
  pick.normal = n;
  return pick;
}

// Whether a pick is the surface the depth is of (the twin of AoGbAgrees): a NaN disagrees.
inline bool NormalsAgree(gb::Vec3 gb_normal, gb::Vec3 depth_normal, float agree_cos = kAgreeCos) { return gb::Dot(gb_normal, depth_normal) >= agree_cos; }

// A character's blend band and the plane's share (the twins of kAoGbSkinBelow, kAoGbSkinBlend and AoGbPlaneWeight).
inline constexpr float kSkinBelow = 0.35f;
inline constexpr float kSkinBlend = 0.2f;
inline float PlaneWeight(float cosine, float agree_cos, bool skin) {
  if (!skin) return cosine >= agree_cos ? 1.0f : 0.0f;
  const float share = (cosine - (agree_cos - kSkinBelow)) * (1.0f / kSkinBlend);
  return share > 0.0f ? std::min(share, 1.0f) : 0.0f;
}

// Whether the pixel is on the edge of the normal image, where the depth's normal is the placeholder (the twin of AoGbOnBorder).
inline bool OnBorder(int x, int y, int width, int height) { return x <= 0 || y <= 0 || x >= width - 1 || y >= height - 1; }

// The normal the normal pass (hlsl/ao_normal_ps.hlsl) gives a pixel, the twin of AoGbChooseNormal: (0, 0, -1) for the sky; else RT1's where the texel has a normal that faces the camera
// and agrees with `depth_normal` (not asked on the image's edge, `border`), else the depth's. `from_plane` (optional) says whether it is the plane's.
inline gb::Vec3 ChooseViewNormal(gb::Vec2 rt1, gb::Vec3 pc, const Rows& rows, gb::Vec3 depth_normal, bool* from_plane = nullptr, bool sky = false, bool border = false,
                                 float agree_cos = kAgreeCos, bool skin = false) {
  if (sky) {
    if (from_plane) {
      *from_plane = false;
    }
    return {0.0f, 0.0f, -1.0f};
  }
  const Pick pick = PickViewNormal(rt1, pc, rows);
  const float share = !pick.taken ? 0.0f : border ? 1.0f : PlaneWeight(gb::Dot(pick.normal, depth_normal), agree_cos, skin);
  if (from_plane) {
    *from_plane = share >= 1.0f;
  }
  if (share >= 1.0f) return pick.normal;
  if (!(share > 0.0f)) return depth_normal;
  return gb::Normalize(depth_normal + (pick.normal - depth_normal) * share);
}

// ---------------------------------------------------------------------------
// the depth's low bits (the twin of AoGbSourceOf / AoGbSetSource, and of the vehicle mark of ao_common.hlsli)
// ---------------------------------------------------------------------------

inline uint32_t BitsOf(float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}
inline float FloatOf(uint32_t bits) {
  float value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}
inline bool IsVehicle(float depth) { return (BitsOf(depth) & 1u) != 0u; }
inline float SetVehicleBit(float depth, bool vehicle) { return FloatOf((BitsOf(depth) & ~1u) | (vehicle ? 1u : 0u)); }
inline uint32_t SourceOf(float depth) { return (BitsOf(depth) >> 1) & 3u; }
inline float SetSource(float depth, uint32_t index) { return FloatOf((BitsOf(depth) & ~6u) | ((index & 3u) << 1)); }

// The pixel of the depth plane (and of RT1, which has the depth's size) that a pixel of the traced image stands for. At full size it is the pixel; at half size the depth pass chose one
// of the block's four samples (index 0 to 3, top left, top right, bottom left, bottom right) and the plane is read at that one, kept inside the plane as the depth pass keeps it.
struct Pixel {
  int32_t x = 0;
  int32_t y = 0;
  bool operator==(const Pixel& o) const { return x == o.x && y == o.y; }
};
constexpr Pixel SourcePixel(Pixel pixel, bool half, uint32_t index, Pixel last) {
  Pixel p = pixel;
  if (half) {
    p.x = pixel.x * 2 + int32_t(index & 1u);
    p.y = pixel.y * 2 + int32_t((index >> 1) & 1u);
  }
  if (p.x > last.x) p.x = last.x;
  if (p.y > last.y) p.y = last.y;
  return p;
}

// ---------------------------------------------------------------------------
// the facing of a sample's surface (the twin of AoGbFacingFromNormal, and the depth's way for the comparison)
// ---------------------------------------------------------------------------

inline float FacingFromNormal(gb::Vec3 normal, gb::Vec3 axis, gb::Vec3 sp, gb::Vec3 dir) {
  gb::Vec3 in_plane = normal - axis * gb::Dot(normal, axis);
  const float length_squared = gb::Dot(in_plane, in_plane);
  if (length_squared < 1.0e-6f) {
    return 1.0f;
  }
  in_plane = in_plane * (1.0f / std::sqrt(length_squared));
  if (gb::Dot(in_plane, sp) > 0.0f) {
    in_plane = in_plane * -1.0f;
  }
  return gb::Saturate(4.0f * gb::Dot(in_plane, dir * -1.0f));
}

// What ao_main_ps.hlsl AoGiSample did before: the surface's tangent in the slice from the sample's own position `sp` and the position one texel on along the slice `sp2`, its normal
// by the cross product with the axis, turned to face the camera, the same weight. 1 where the tangent is not a direction (or the second depth is missing: the caller's rule).
inline float FacingFromTangent(gb::Vec3 sp, gb::Vec3 sp2, gb::Vec3 axis, gb::Vec3 dir) {
  const gb::Vec3 tangent = sp2 - sp;
  if (!(gb::Dot(tangent, tangent) > 1e-10f)) {
    return 1.0f;
  }
  gb::Vec3 normal = gb::Cross(tangent, axis);
  const float length_n = gb::Length(normal);
  if (!(length_n > 1e-6f)) {
    return 1.0f;
  }
  normal = normal * (1.0f / length_n);
  if (gb::Dot(normal, sp) > 0.0f) {
    normal = normal * -1.0f;
  }
  return gb::Saturate(4.0f * gb::Dot(normal, dir * -1.0f));
}

// ---------------------------------------------------------------------------
// when a frame uses the plane, and what the frame asks the G-buffer for
// ---------------------------------------------------------------------------

// Who takes the plane's normal. The occlusion (screen, cheap and ray traced, with its filters and history) and the bounce light take it only while
// mcla_gpu_ao_gbuffer_normals (debug, live, off by default) is on, or in the pause menu, photo mode and garage; in the play view they take the depth's.
// The contact shadows and the final apply take it whenever the contact shadows are on: their light on a face is faceted with the depth's normal.
constexpr bool OcclusionNormals(bool setting, bool pause_fx) { return setting || pause_fx; }

// The planes the occlusion asks the G-buffer for, for a consumer that takes the normal while its effects are on: RT1 only (the normal): the
// albedo the bounce light will want is the next step, and asking for it before a stage writes it only makes the sidecar bigger. The G-buffer makes the sidecar only while a consumer
// asks (GBuffer::Want), so with the setting and the contact shadows off no image exists and no draw of the game changes.
constexpr uint32_t PlanesWanted(bool setting, bool occlusion_or_contact_on) {
  return (setting && occlusion_or_contact_on) ? gb::PlaneBit(gb::kPlaneNormal) : 0u;
}
constexpr uint32_t BouncePlanesWanted(bool setting, bool bounce_on) {
  return (setting && bounce_on) ? gb::PlaneBit(gb::kPlaneNormal) : 0u;
}

// The normal image marks a character's pixels (hlsl/ao_common.hlsli), and only the material plane says which pixels those are. The contact shadows ask
// for that plane while the player's car casts a sun shadow (its map or the traced one), whatever else the frame wants of it: without the mark a driver
// keeps a lit band along the shadow's edge. No car shadow, nothing asked. The sidecar carries all its planes already, so this turns writes on.
constexpr uint32_t CharacterMarkPlanes(bool contact, bool car_map_on, bool car_traced) {
  return (contact && (car_map_on || car_traced)) ? gb::PlaneBit(gb::kPlaneMaterial) : 0u;
}

// Why a frame does or does not use the G-buffer's normals (the log says the reason when it changes).
enum class Why : uint8_t {
  kUsed,
  kSettingOff,        // mcla_gpu_ao_gbuffer_normals is off
  kNoGBuffer,         // the renderer has no G-buffer object (a build without it)
  kPauseView,         // the 4x views have no sidecar (gbuffer_rules.h Decide: kPauseView)
  kNoNormalPlane,     // the frame published no normal plane (nothing asked it in time, a cutscene, the memory cap, no stage writes it)
  kSizeDiffers,       // the plane is not the depth target's width (a render scale change in flight), or does not cover the picture
  kNoCamera,          // no rotation for the frame (no camera of this kind of view yet)
  kCameraStale,       // the vertex constants may hold a camera that turned, and are not known to
  kPipelinePending,   // the normal pass's pipeline is being made in the background (a frame never waits for a compile)
  kImageFailed,       // the normal image (or the shader of the pass) could not be made
  kCount,
};
constexpr const char* WhyName(Why why) {
  switch (why) {
    case Why::kUsed: return "used";
    case Why::kSettingOff: return "mcla_gpu_ao_gbuffer_normals is off";
    case Why::kNoGBuffer: return "no G-buffer in this renderer";
    case Why::kPauseView: return "the pause menu's / the map's / the garage's world has no sidecar";
    case Why::kNoNormalPlane: return "the frame has no normal plane (the G-buffer was not asked in time, a cutscene, the memory cap)";
    case Why::kSizeDiffers: return "the normal plane's size is not the depth target's, or does not cover the picture (a render scale change in flight)";
    case Why::kNoCamera: return "no camera of this kind of view yet";
    case Why::kCameraStale: return "the vertex constants' camera may have turned and is not known to be the camera";
    case Why::kPipelinePending: return "the normal pass's pipeline is still being made";
    case Why::kImageFailed: return "the normal image could not be made";
    case Why::kCount: break;
  }
  return "?";
}
struct FrameFacts {
  bool setting = true;
  bool gbuffer_present = true;
  bool play_view = true;
  bool pause_fx = false;
  bool frame_has_normal = false;   // GBufferFrame::Has(kPlaneNormal)
  uint32_t plane_width = 0;        // GBufferFrame::width / height
  uint32_t plane_height = 0;
  uint32_t render_width = 0;       // the picture's size in host pixels (Plan::render): the part of the target the resolve copies, at its top left corner
  uint32_t render_height = 0;
  uint32_t target_width = 0;       // the main view's depth target's width in host pixels (the guest's 1280 times the scale): the width the sidecar is made at (the scale in flight shows in it)
  Camera camera = Camera::kNone;
  bool pipeline_ready = true;
};
constexpr Why Decide(const FrameFacts& f) {
  if (!f.setting) return Why::kSettingOff;
  if (!f.gbuffer_present) return Why::kNoGBuffer;
  if (!f.play_view && !f.pause_fx) return Why::kPauseView;
  if (!f.frame_has_normal) return Why::kNoNormalPlane;
  // The plane has the main colour target's size, not the picture's: the guest's target is 1280 x 736 and the picture (the resolve's rectangle) 1280 x 720 in its top left corner, so the plane is 1920 x 1104
  // at 1.5x where the picture is 1920 x 1080. A pixel of the picture is the plane's texel at the same place, whatever the plane's height. What is checked: the plane's width is the depth target's (a render
  // scale change in flight leaves the plane at the old scale, and the scale shows in the width) and the plane covers the picture. Comparing with the whole picture failed because it is never
  // equal, so no frame ever took the plane.
  if (f.plane_width != f.target_width || f.render_width > f.plane_width || f.render_height > f.plane_height) return Why::kSizeDiffers;
  if (f.camera == Camera::kNone) return Why::kNoCamera;
  if (f.camera == Camera::kStale) return Why::kCameraStale;
  if (!f.pipeline_ready) return Why::kPipelinePending;
  return Why::kUsed;
}

// ---------------------------------------------------------------------------
// the images, and the slots in the passes' push blocks
// ---------------------------------------------------------------------------

// What a frame holds: the normal image at the traced size, and one of the picture's size where the contact shadows keep that size beside a half size occlusion (ao_size.h; their
// march, their filter and the apply read it). Where the traced size is the picture's the one image serves all.
struct Images {
  bool ao = false;            // the image at the traced size
  bool full = false;          // the image at the picture's size
  uint64_t bytes = 0;
};
constexpr uint64_t NormalBytes(uint32_t width, uint32_t height) {
  return uint64_t(width) * height * kNormalImageBytesPerPixel;
}
constexpr Images ImagesFor(bool used, uint32_t ao_width, uint32_t ao_height, uint32_t render_width, uint32_t render_height, bool split_contact, bool apply) {
  Images images;
  if (!used) return images;
  images.ao = true;
  images.bytes = NormalBytes(ao_width, ao_height);
  if (split_contact && apply) {
    images.full = true;
    images.bytes += NormalBytes(render_width, render_height);
  }
  return images;
}

// Which of the images a consumer reads. The occlusion's passes read the traced one; the contact shadows the full size one when they have it (else the traced one); the apply pass, which
// runs at the picture's size, the full size one, or the traced one where that is the picture's size, and none where it is half size and the contact shadows are not at the picture's
// size: the apply can then read the original plane directly (a half size image sampled for a full size pixel would take the other side of a depth edge).
enum class Which : uint8_t { kNone, kAo, kFull };
constexpr bool WantNormals(bool requested, bool contact) { return requested || contact; }
// (The pause menu, photo mode and garage keep the depth's normal where no image has the picture's size.)
constexpr bool DirectApply(bool contact, bool plane_ready, bool pause_fx, Which image) {
  return contact && plane_ready && !pause_fx && image == Which::kNone;
}
constexpr Which ContactReads(bool split_contact) { return split_contact ? Which::kFull : Which::kAo; }
constexpr Which ApplyReads(bool split_contact, bool traced_at_half) { return split_contact ? Which::kFull : (traced_at_half ? Which::kNone : Which::kAo); }

// The slot of a normal image in the high 16 bits of a word whose low 16 bits are another bindless slot or a small number (kBindlessTextureCount is 32768: a slot is 15 bits). 0 is
// "no image": the slot 0 is the heap's reserved null texture, never an allocated one (descriptors.h).
inline constexpr uint32_t kSlotShift = 16;
constexpr uint32_t PackHigh(uint32_t low, uint32_t slot) { return low | (slot << kSlotShift); }
constexpr uint32_t HighSlot(uint32_t word) { return word >> kSlotShift; }
constexpr uint32_t LowHalf(uint32_t word) { return word & 0xFFFFu; }

}  // namespace mcla::gpu::ao_gbuffer

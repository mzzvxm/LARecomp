#pragma once
// ===========================================================================
// MCLA GPU renderer -- Parallax Occlusion Mapping (roads, sidewalks, terrain)
// ===========================================================================
// Supplies the 160-byte PomConstants block for shaderpack feature kFeaturePom
// (feature 21) on MCLA's day & night road, tunnel road, river road, sidewalk,
// ground, and terrain pixel shaders:
//   - Camera-relative NDC-to-world inverse matrix (CPU double-precision) so
//     every day & night shader gets exact, jitter-free camToPos from SV_Position
//     with ZERO vertex shader edits.
//   - Live sun & moon direction capture from MCLA's xSkyhat draws so POM
//     self-shadowing & relief shading work seamlessly day AND night.
//   - Live A/B height-source selectors (including Hybrid Asphalt + Raised Black
//     Tarmac Repairs), puddle flattening, self-shadowing, and 6 debug views
//     (including Split-Screen A/B) controllable via F4 under MCLA/GPU/POM.
//
// Threading: render thread for BeginFrame / OnMainDraw / FillConstants;
// F4 settings are live and thread-safe via rex::SettingOwner.

#include <cstdint>
#include <string_view>

#include <plume_render_interface_types.h>

#include "constants.h"

namespace mcla::gpu {

namespace pom {

// 176-byte constant block matching DeclareConstants in src/shaderpack/variants/pom.cpp.
struct PomConstants {
  float inv_vp0[4] = {};  // row 0 of camera-relative NDC->world inverse (maps [ndc,1] -> camToPos.x)
  float inv_vp1[4] = {};  // row 1 (camToPos.y)
  float inv_vp2[4] = {};  // row 2 (camToPos.z)
  float inv_vp3[4] = {};  // row 3 (camToPos.w)
  float vp_inv[4] = {};   // x = vp.x, y = vp.y, z = 1/vp.width, w = 1/vp.height
  float cam_pos[4] = {};  // xyz = camera world pos, w = road_depth (0 = off)
  float sun_dir[4] = {};  // xyz = active sun/moon dir (toward light), w = shadow_strength
  float params0[4] = {};  // x = road_source, y = sidewalk_source, z = terrain_source, w = smoothing
  float params1[4] = {};  // x = max_steps, y = grazing_limit, z = fade_start, w = fade_end
  float params2[4] = {};  // x = tarmac_boost, y = puddle_flatten, z = shadow_fade_end, w = debug_mode (0..6)
  float params3[4] = {};  // x = sidewalk_depth, y = terrain_depth, z = highpass_gain, w = highpass_lod
};
static_assert(sizeof(PomConstants) == 176);

struct SettingsSnapshot {
  bool enable = true;
  float road_depth = 0.024f;
  float sidewalk_depth = 0.028f;
  float terrain_depth = 0.038f;

  int32_t road_source = 5;      // 5 = Hybrid Asphalt + Raised Black Tarmac Repairs
  int32_t sidewalk_source = 2;  // 2 = High-Pass Diffuse (Bright = High)
  int32_t terrain_source = 0;   // 0 = Diffuse Luminance (Bright = High)

  float highpass_gain = 1.60f;
  float highpass_lod = 3.50f;
  float smoothing = 0.50f;
  float tarmac_boost = 0.35f;
  float puddle_flatten = 0.85f;
  float normal_strength = 0.65f;

  int32_t max_steps = 16;
  float grazing_limit = 0.18f;
  float fade_start = 12.0f;
  float fade_end = 40.0f;
  float shadow_strength = 0.65f;
  float shadow_fade_end = 24.0f;

  int32_t debug_view = 0;
  bool diagnostic_log = false;
};

void RegisterSettings();
SettingsSnapshot ReadSettings();
bool VariantSelected();
PomConstants OffConstants();

}  // namespace pom

class PomState {
 public:
  PomState();

  void BeginFrame();
  void OnMainDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity);

  void FillConstants(const ConstantBanks::Banks& banks,
                     const plume::RenderViewport& viewport, const float pos_scale[3],
                     const float pos_offset[3], pom::PomConstants* out);

 private:
  void LogDiagnostics();

  pom::SettingsSnapshot settings_{};

  float sun_dir_[3] = {0.32f, 0.72f, 0.62f};
  float moon_dir_[3] = {-0.32f, 0.55f, -0.62f};
  float moon_vis_ = 0.0f;

  // Diagnostic telemetry
  bool logged_first_ = false;
  uint32_t frames_since_log_ = 0;
  uint32_t draws_valid_ = 0;
  uint32_t draws_invalid_ = 0;
  float last_cam_[3] = {};
};

}  // namespace mcla::gpu

#pragma once
// ===========================================================================
// MCLA GPU renderer -- paint-aware GTR/GGX specular & procedural raindrops
// ===========================================================================
// Supplies the 112-byte CarPaintConstants block for shaderpack feature
// kFeatureCarPaint (feature 20) on both vehicle paint and vehicle glass:
//   - CPU-inverted car gWorld matrix (VS c0..c3 -> 3x4 world-to-object) so
//     raindrops flow in exact car-body object space on every body panel AND
//     every windshield/window with ZERO vertex shader edits.
//   - Independent live sun/moon capture from MCLA's xSkyhat draws.
//   - Automatic rain detection from MCLA's Weather_GetWeights() (Stormy) +
//     wetness (VS c43) and game-clock-synced animation (world_clock::Hour()).
//   - Periodic [car-paint] diagnostic telemetry (draw counts, gWorld status,
//     live DL0/DL1/DL4/gInvColorExpBias, weather, rain_amount, rain_time_s).
//
// Threading: render thread for BeginFrame / OnMainDraw / FillConstants;
// F4 settings are live and thread-safe via rex::SettingOwner.

#include <cstdint>

#include "constants.h"

namespace mcla::gpu {

namespace car_paint {

// 176-byte constant block matching DeclareConstants in src/shaderpack/variants/car_paint.cpp.
struct CarPaintConstants {
  float sun[4] = {};      // xyz = active directional light dir (toward sun/moon), w = ggx_strength
  float light[4] = {};    // xyz = active linear light radiance color, w = gtr_gamma
  float rain0[4] = {};    // x = rain_amount (0..1), y = rain_time_s, z = rain_running, w = rain_bump
  float rain1[4] = {};    // x = rain_size, y = flake_spec, z = wet_gloss, w = debug_view (0..3)
  float inv_m0[4] = {};   // row 0 of CPU-inverted car gWorld (world -> car object space)
  float inv_m1[4] = {};   // row 1 of CPU-inverted car gWorld
  float inv_m2[4] = {};   // row 2 of CPU-inverted car gWorld
  float pt0_pos[4] = {};  // xyz = MCLA dynamic point light 0 world pos (garage/traffic/lamp), w = invRange
  float pt0_col[4] = {};  // xyz = MCLA dynamic point light 0 linear RGB radiance
  float pt1_pos[4] = {};  // xyz = MCLA dynamic point light 1 world pos, w = invRange
  float pt1_col[4] = {};  // xyz = MCLA dynamic point light 1 linear RGB radiance
};
static_assert(sizeof(CarPaintConstants) == 176);

struct SettingsSnapshot {
  bool enable = true;
  float ggx_strength = 1.00f;
  float gtr_gamma = 2.00f;
  float flake_spec = 1.00f;

  bool rain_enable = true;
  bool rain_auto = true;
  float rain_amount = 0.00f;
  float rain_body_density = 1.00f;
  float rain_window_density = 0.80f;
  float rain_running = 1.00f;
  float rain_speed = 0.20f;
  float rain_size = 1.00f;
  float rain_bump = 0.85f;
  float rain_window_bump = 1.20f;
  float wet_gloss = 1.00f;

  int32_t debug_view = 0;
  bool diagnostic_log = false;
};

void RegisterSettings();
SettingsSnapshot ReadSettings();
bool VariantSelected();
CarPaintConstants OffConstants();

}  // namespace car_paint

class CarPaintState {
 public:
  CarPaintState();

  // Updates game-clock-synced raindrop timer, smooth weather-driven rain, and periodic diagnostics.
  void BeginFrame();

  // Captures live sun/moon direction & color from MCLA's xSkyhat draws and wetness from world VS c43.
  void OnMainDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity);

  // Writes the 112-byte CarPaintConstants block (including CPU-inverted car gWorld from banks.vs)
  // and records live diagnostic telemetry for the draw.
  void FillConstants(const ConstantBanks::Banks& banks, uint64_t ps_identity,
                     car_paint::CarPaintConstants* out);

 private:
  void LogDiagnostics();

  car_paint::SettingsSnapshot settings_{};

  // Captured sky telemetry (independent of VolumetricClouds)
  float sun_dir_[3] = {0.32f, 0.72f, 0.62f};
  float sun_col_[3] = {1.0f, 0.95f, 0.86f};
  float moon_dir_[3] = {-0.32f, 0.55f, -0.62f};
  float moon_col_[3] = {0.42f, 0.54f, 0.76f};
  float moon_vis_ = 0.0f;
  bool have_sky_ = false;
  uint32_t sky_draws_interval_ = 0;

  // Live weather & wetness tracking
  float wetness_ = 0.095f;
  float weather_w_[4] = {1.0f, 0.0f, 0.0f, 0.0f};  // Nice, Cloudy, Stormy, Foggy
  bool have_weather_weights_ = false;
  float smooth_rain_ = 0.0f;

  // Game-clock-synced raindrop animation timer (freezes on pause, scales with Zone slow-motion)
  float rain_time_s_ = 0.0f;
  float prev_world_hour_ = -1.0f;
  uint32_t last_hour_jumps_ = 0;

  // Per-interval diagnostic counters (logged every 300 frames when diagnostic_log is enabled)
  uint32_t frames_since_log_ = 0;
  bool logged_first_draw_ = false;
  uint32_t draws_custom_paint_ = 0;
  uint32_t draws_traffic_paint_ = 0;
  uint32_t draws_car_glass_ = 0;
  uint32_t draws_traffic_glass_ = 0;
  uint32_t draws_opaque_glass_ = 0;
  uint32_t gworld_valid_ = 0;
  uint32_t gworld_invalid_ = 0;

  // Last observed player-car PS_CarPaint material registers (DL0, DL1, DL4, gInvColorExpBias)
  bool have_paint_sample_ = false;
  float sample_dl0_[4] = {};
  float sample_dl1_[4] = {};
  float sample_dl4_[4] = {};
  float sample_exp_bias_ = 1.0f;
};

}  // namespace mcla::gpu

#pragma once
// ===========================================================================
// MCLA GPU renderer -- paint-aware GTR/GGX specular & procedural raindrops
// ===========================================================================
// Supplies the 64-byte CarPaintConstants block for shaderpack feature
// kFeatureCarPaint (feature 20) and tracks live MCLA sun/moon lighting,
// weather-driven rain accumulation, and game-clock-synced raindrop motion
// independently of VolumetricClouds.
//
// Threading: render thread for BeginFrame / OnMainDraw / FillConstants;
// F4 settings are live and thread-safe via rex::SettingOwner.

#include <cstdint>

#include "constants.h"

namespace mcla::gpu {

namespace car_paint {

// 64-byte constant block matching DeclareConstants in src/shaderpack/variants/car_paint.cpp.
struct CarPaintConstants {
  float sun[4] = {};    // xyz = active directional light dir (toward sun/moon), w = ggx_strength
  float light[4] = {};  // xyz = active linear light radiance color, w = gtr_gamma
  float rain0[4] = {};  // x = rain_amount (0..1), y = rain_time_s, z = rain_running, w = rain_bump
  float rain1[4] = {};  // x = rain_size, y = flake_spec, z = wet_gloss, w = debug_view (0..3)
};
static_assert(sizeof(CarPaintConstants) == 64);

struct SettingsSnapshot {
  bool enable = true;
  float ggx_strength = 1.00f;
  float gtr_gamma = 2.00f;
  float flake_spec = 1.00f;

  bool rain_enable = true;
  bool rain_auto = true;
  float rain_amount = 0.00f;
  float rain_running = 1.00f;
  float rain_speed = 1.00f;
  float rain_size = 1.00f;
  float rain_bump = 0.85f;
  float wet_gloss = 1.00f;

  int32_t debug_view = 0;
};

// Registers the MCLA/GPU/Car Paint F4 settings owner.
void RegisterSettings();

// Reads live F4 settings into a plain snapshot.
SettingsSnapshot ReadSettings();

// Fast check for pipelines.cpp WantedFeatures(): true when mcla_gpu_car_paint is enabled.
bool VariantSelected();

// Returns a neutral disabled block (zero specular, zero rain).
CarPaintConstants OffConstants();

}  // namespace car_paint

class CarPaintState {
 public:
  CarPaintState();

  // Updates game-clock-synced raindrop timer and smooth weather-driven rain accumulation.
  void BeginFrame();

  // Captures live sun/moon direction & color from MCLA's xSkyhat draws and wetness from world VS c43.
  void OnMainDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity);

  // Writes the 64-byte CarPaintConstants block for kFeatureCarPaint draws.
  void FillConstants(car_paint::CarPaintConstants* out) const;

 private:
  car_paint::SettingsSnapshot settings_{};

  // Captured sky telemetry (independent of VolumetricClouds)
  float sun_dir_[3] = {0.32f, 0.72f, 0.62f};
  float sun_col_[3] = {1.0f, 0.95f, 0.86f};
  float moon_dir_[3] = {-0.32f, 0.55f, -0.62f};
  float moon_col_[3] = {0.42f, 0.54f, 0.76f};
  float moon_vis_ = 0.0f;
  bool have_sky_ = false;

  // Live weather & wetness tracking
  float wetness_ = 0.095f;
  float weather_w_[4] = {1.0f, 0.0f, 0.0f, 0.0f};  // Nice, Cloudy, Stormy, Foggy
  float smooth_rain_ = 0.0f;

  // Game-clock-synced raindrop animation timer (freezes on pause, scales with Zone slow-motion)
  float rain_time_s_ = 0.0f;
  float prev_world_hour_ = -1.0f;
  uint32_t last_hour_jumps_ = 0;
};

}  // namespace mcla::gpu

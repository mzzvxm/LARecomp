#pragma once
// ===========================================================================
// MCLA GPU renderer -- volumetric clouds F4 settings
// ===========================================================================
// Registered via larecomp::settings::RegisterExtraOwner so every control
// appears live in the F4 Settings overlay, console, CLI, and larecomp.toml.

#include <cstdint>
#include <string>

namespace mcla::gpu::clouds {

enum class Quality : uint8_t {
  kOff = 0,
  kQuarter = 1,
  kHalf = 2,
  kFull = 3,
};

enum class DebugView : uint8_t {
  kOff = 0,
  kMarch = 1,
  kHistory = 2,
  kTransmittance = 3,
  kPano = 4,
};

struct WeatherPresetSnapshot {
  float l0_cov_min = 0.0f;
  float l0_cov_max = 0.0f;
  float l0_alt = 800.0f;
  float l0_thickness = 900.0f;
  float l0_ext = 8.0f;
  float l0_stratus = 0.0f;
  float l1_cov_min = 0.0f;
  float l1_cov_max = 0.0f;
  float l1_alt = 1200.0f;
  float l1_thickness = 1300.0f;
  float l1_ext = 8.0f;
  float sun_mul = 1.0f;
  float sky_mul = 1.0f;
  float amb_mul = 1.0f;
  float lum_mul = 1.0f;
  float wind_speed = 85.0f;
  float wind_evo = 0.55f;
  float saturation = 1.0f;
  float aerial_perspective = 3.0f;
  float height_offset = 0.0f;
};

struct SettingsSnapshot {
  Quality quality = Quality::kOff;
  bool hide_vanilla_2d = true;
  float native_2d_opacity = 0.50f;
  bool reflections = true;
  float sun_occlusion = 1.00f;

  bool weather_auto = true;
  int32_t weather_preset = 0;  // 0=Nice, 1=Cloudy, 2=Stormy, 3=Foggy (matches MCLA Weather_GetIndex)

  float coverage = 1.00f;
  float density = 1.00f;
  float detail = 0.80f;
  float wind_speed = 1.00f;
  float evolution = 1.00f;

  float sun_intensity = 1.20f;
  float ambient_intensity = 1.20f;
  float silver_lining = 1.00f;
  float fog_blend = 1.00f;
  int32_t march_steps = 0;  // 0 = RDR1 adaptive auto, 16..96 = manual override

  DebugView debug_view = DebugView::kOff;

  // Physically Based Sky (ported from RealityFX RDR1 rdr1_pbrsky.hlsli)
  bool pbr_sky_enable = false;
  float pbr_sky_strength = 0.65f;
  float pbr_sky_exposure = 0.72f;
  float pbr_sky_blue_depth = 0.45f;
  float pbr_sky_palette = 0.20f;
  float pbr_sky_turbidity = 1.00f;
  float pbr_sky_rayleigh = 1.25f;
  float pbr_sky_ozone = 2.00f;
  float pbr_sky_multiscatter = 1.00f;
  float pbr_sky_sun_glow = 0.85f;
  float pbr_sky_hdr_limit = 1.00f;
  int32_t pbr_sky_steps = 12;
  int32_t pbr_sky_debug = 0;  // 0=Off, 1=Physical colours, 2=Stock gradient, 3=Raw model

  // Per-weather fine-tuning presets matching MCLA's 4 engine weathers:
  // 0=Nice, 1=Cloudy, 2=Stormy, 3=Foggy
  WeatherPresetSnapshot presets[4]{};
};

// Reads all live F4 volumetric cloud settings into a plain POD snapshot.
SettingsSnapshot ReadSettings();

// Convenience: current effective native 2D cloud opacity (1.0 when volumetric clouds are off).
float EffectiveNative2dOpacity();

// Ensures the static SettingOwner is linked and registered at startup.
void RegisterSettings();

}  // namespace mcla::gpu::clouds

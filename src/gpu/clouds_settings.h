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

struct SettingsSnapshot {
  Quality quality = Quality::kOff;
  bool hide_vanilla_2d = true;
  float native_2d_opacity = 0.50f;
  bool reflections = true;
  float sun_occlusion = 1.00f;

  bool weather_auto = true;
  int32_t weather_preset = 1;  // 0=Clear, 1=Fair, 2=Cloudy, 3=Rainy, 4=Stormy, 5=Overcast

  float coverage = 1.00f;
  float density = 1.00f;
  float base_height = 1400.0f;
  float thickness = 2200.0f;
  float detail = 1.00f;
  float wind_speed = 1.00f;
  float evolution = 1.00f;

  float sun_intensity = 1.00f;
  float ambient_intensity = 1.00f;
  float silver_lining = 1.00f;
  float fog_blend = 1.00f;
  int32_t march_steps = 0;  // 0 = RDR1 adaptive auto, 16..96 = manual override

  DebugView debug_view = DebugView::kOff;
};

// Reads all live F4 volumetric cloud settings into a plain POD snapshot.
SettingsSnapshot ReadSettings();

// Convenience: current effective native 2D cloud opacity (1.0 when volumetric clouds are off).
float EffectiveNative2dOpacity();

// Ensures the static SettingOwner is linked and registered at startup.
void RegisterSettings();

}  // namespace mcla::gpu::clouds

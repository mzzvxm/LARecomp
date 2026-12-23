#include "clouds_settings.h"

#include <algorithm>
#include <cctype>
#include <string>

#include "settings/larecomp_settings.h"

namespace mcla::gpu::clouds {
namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

Quality ParseQuality(const std::string& raw) {
  const std::string v = Lower(raw);
  if (v == "quarter" || v == "low" || v == "1") return Quality::kQuarter;
  if (v == "half" || v == "medium" || v == "on" || v == "true" || v == "2") return Quality::kHalf;
  if (v == "full" || v == "high" || v == "ultra" || v == "3") return Quality::kFull;
  return Quality::kOff;
}

DebugView ParseDebugView(const std::string& raw) {
  const std::string v = Lower(raw);
  if (v == "march" || v == "1") return DebugView::kMarch;
  if (v == "hist" || v == "history" || v == "2") return DebugView::kHistory;
  if (v == "transmittance" || v == "trans" || v == "alpha" || v == "3") return DebugView::kTransmittance;
  if (v == "pano" || v == "panorama" || v == "4") return DebugView::kPano;
  return DebugView::kOff;
}

class CloudSettingsOwner final : public rex::SettingOwner {
 public:
  CloudSettingsOwner() : SettingOwner("larecomp") { larecomp::settings::RegisterExtraOwner(*this); }

  REX_SETTING(std::string, mcla_gpu_clouds, "half",
              "Volumetric clouds quality: off, quarter, half, full. Live.");
  REX_SETTING(bool, mcla_gpu_clouds_hide_vanilla, true,
              "Scale MCLA's built-in 2D procedural clouds using mcla_gpu_clouds_native_2d_opacity while volumetric clouds are active. Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_native_2d_opacity, 0.50,
              "Opacity multiplier for MCLA's native 2D procedural clouds when volumetric clouds are active (0.0 = hidden, 0.5 = half, 1.0 = full). Live.");
  REX_SETTING(bool, mcla_gpu_clouds_reflections, true,
              "Render 512x128 cloud panorama for RT reflections and car environment maps. Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_sun_occlusion, 1.00,
              "How strongly volumetric clouds occlude sun shafts (0.0 = none, 1.0 = default, 2.0 = strong). Live.");

  REX_SETTING(bool, mcla_gpu_clouds_weather_auto, true,
              "Automatically drive cloud presets from MCLA's live engine weather weights (Nice/Cloudy/Stormy/Foggy). Live.");
  REX_SETTING(rex::i32, mcla_gpu_clouds_weather_preset, 1,
              "Manual cloud weather preset when weather_auto is false: 0=Clear, 1=Fair, 2=Cloudy, 3=Rainy, 4=Stormy, 5=Overcast. Live.");

  REX_SETTING(rex::f64, mcla_gpu_clouds_coverage, 1.00,
              "Volumetric cloud coverage multiplier (0.0 to 2.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_density, 1.00,
              "Volumetric cloud extinction/density multiplier (0.0 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_base_height, 1400.0,
              "Volumetric cloud layer bottom altitude in metres (400 to 6000). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_thickness, 2200.0,
              "Volumetric cloud layer vertical thickness in metres (400 to 8000). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_detail, 1.00,
              "Volumetric cloud high-frequency Worley/curl erosion detail (0.0 to 2.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_wind_speed, 1.00,
              "Volumetric cloud wind drift speed multiplier (0.0 to 5.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_evolution, 1.00,
              "Volumetric cloud morph/billow evolution speed multiplier (0.0 to 3.0). Live.");

  REX_SETTING(rex::f64, mcla_gpu_clouds_sun_intensity, 1.00,
              "Volumetric cloud direct sun/moon scattering brightness (0.0 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_ambient_intensity, 1.00,
              "Volumetric cloud sky/ambient fill light multiplier (0.0 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_silver_lining, 1.00,
              "Volumetric cloud forward-scattering silver lining intensity (0.0 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_clouds_fog_blend, 1.00,
              "Volumetric cloud horizon aerial perspective blend (0.0 to 2.0). Live.");
  REX_SETTING(rex::i32, mcla_gpu_clouds_march_steps, 0,
              "Volumetric cloud raymarch step count (0 = RDR1 adaptive auto, or 16 to 96 manual override). Live.");

  REX_SETTING(std::string, mcla_gpu_clouds_debug_view, "off",
              "Diagnostic view for volumetric clouds: off, march, hist, transmittance, pano. Live.");
};

CloudSettingsOwner& Owner() {
  static CloudSettingsOwner* owner = new CloudSettingsOwner();
  return *owner;
}

[[maybe_unused]] const CloudSettingsOwner& g_clouds_settings_registered = Owner();

}  // namespace

void RegisterSettings() { (void)Owner(); }

SettingsSnapshot ReadSettings() {
  const CloudSettingsOwner& o = Owner();
  SettingsSnapshot s;
  s.quality = ParseQuality(o.mcla_gpu_clouds.Get());
  s.hide_vanilla_2d = o.mcla_gpu_clouds_hide_vanilla.Get();
  s.native_2d_opacity = std::clamp(static_cast<float>(o.mcla_gpu_clouds_native_2d_opacity.Get()), 0.0f, 1.0f);
  s.reflections = o.mcla_gpu_clouds_reflections.Get();
  s.sun_occlusion = std::clamp(static_cast<float>(o.mcla_gpu_clouds_sun_occlusion.Get()), 0.0f, 2.0f);

  s.weather_auto = o.mcla_gpu_clouds_weather_auto.Get();
  s.weather_preset = std::clamp(static_cast<int32_t>(o.mcla_gpu_clouds_weather_preset.Get()), 0, 5);

  s.coverage = std::clamp(static_cast<float>(o.mcla_gpu_clouds_coverage.Get()), 0.0f, 2.0f);
  s.density = std::clamp(static_cast<float>(o.mcla_gpu_clouds_density.Get()), 0.0f, 3.0f);
  s.base_height = std::clamp(static_cast<float>(o.mcla_gpu_clouds_base_height.Get()), 400.0f, 6000.0f);
  s.thickness = std::clamp(static_cast<float>(o.mcla_gpu_clouds_thickness.Get()), 400.0f, 8000.0f);
  s.detail = std::clamp(static_cast<float>(o.mcla_gpu_clouds_detail.Get()), 0.0f, 2.0f);
  s.wind_speed = std::clamp(static_cast<float>(o.mcla_gpu_clouds_wind_speed.Get()), 0.0f, 5.0f);
  s.evolution = std::clamp(static_cast<float>(o.mcla_gpu_clouds_evolution.Get()), 0.0f, 3.0f);

  s.sun_intensity = std::clamp(static_cast<float>(o.mcla_gpu_clouds_sun_intensity.Get()), 0.0f, 3.0f);
  s.ambient_intensity = std::clamp(static_cast<float>(o.mcla_gpu_clouds_ambient_intensity.Get()), 0.0f, 3.0f);
  s.silver_lining = std::clamp(static_cast<float>(o.mcla_gpu_clouds_silver_lining.Get()), 0.0f, 3.0f);
  s.fog_blend = std::clamp(static_cast<float>(o.mcla_gpu_clouds_fog_blend.Get()), 0.0f, 2.0f);
  const int32_t raw_steps = static_cast<int32_t>(o.mcla_gpu_clouds_march_steps.Get());
  s.march_steps = (raw_steps <= 0) ? 0 : std::clamp(raw_steps, 16, 96);

  s.debug_view = ParseDebugView(o.mcla_gpu_clouds_debug_view.Get());
  return s;
}

float EffectiveNative2dOpacity() {
  const SettingsSnapshot s = ReadSettings();
  if (s.quality == Quality::kOff || !s.hide_vanilla_2d) {
    return 1.0f;
  }
  return s.native_2d_opacity;
}

}  // namespace mcla::gpu::clouds

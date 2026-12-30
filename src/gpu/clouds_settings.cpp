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
  if (v == "low" || v == "quarter" || v == "1") return Quality::kQuarter;
  if (v == "balanced" || v == "half" || v == "medium" || v == "on" || v == "true" || v == "2") return Quality::kHalf;
  if (v == "high" || v == "full" || v == "ultra" || v == "3") return Quality::kFull;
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

#define DEFINE_WEATHER_SETTINGS(tag, label, l0cmin, l0cmax, l0alt, l0thk, l0ext, l1cmin, l1cmax, l1alt, l1thk, l1ext, sunm, skym, ambm, lumm, wnd, evo, sat, air, hgt) \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l0_cov_min, l0cmin, label " preset: L0 cumulus coverage min (0.0 to 1.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l0_cov_max, l0cmax, label " preset: L0 cumulus coverage max (0.0 to 1.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l0_alt, l0alt, label " preset: L0 cumulus base altitude in m (100 to 6000). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l0_thickness, l0thk, label " preset: L0 cumulus thickness in m (100 to 6000). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l0_ext, l0ext, label " preset: L0 cumulus light extinction (0.1 to 20.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l0_stratus, 0.0, label " preset: L0 cumulus-to-stratus blend (0.0 to 1.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l1_cov_min, l1cmin, label " preset: L1 altocumulus coverage min (0.0 to 1.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l1_cov_max, l1cmax, label " preset: L1 altocumulus coverage max (0.0 to 1.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l1_alt, l1alt, label " preset: L1 altocumulus base altitude in m (100 to 6000). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l1_thickness, l1thk, label " preset: L1 altocumulus thickness in m (100 to 6000). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_l1_ext, l1ext, label " preset: L1 altocumulus light extinction (0.1 to 20.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_sun, sunm, label " preset: direct sun power multiplier (0.0 to 3.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_sky, skym, label " preset: sky inscatter multiplier (0.0 to 3.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_amb, ambm, label " preset: ambient scatter multiplier (0.0 to 3.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_lum, lumm, label " preset: luminescence brightness multiplier (0.0 to 3.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_wind, wnd, label " preset: wind drift speed (0 to 500). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_evo, evo, label " preset: cloud billow evolution speed (0.0 to 3.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_sat, sat, label " preset: ambient color saturation (0.0 to 3.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_aerial, air, label " preset: aerial perspective strength (0.0 to 5.0). Live.", rex::kDebugOnly); \
  REX_SETTING(rex::f64, mcla_gpu_clouds_w_##tag##_height, hgt, label " preset: global base height offset in m (-2000 to 4000). Live.", rex::kDebugOnly);

class CloudSettingsOwner final : public rex::SettingOwner {
 public:
  CloudSettingsOwner() : SettingOwner("larecomp") { larecomp::settings::RegisterExtraOwner(*this); }

  // --- Tuning and diagnostic values (MCLA/GPU/Clouds), all debug settings. The two rows' own settings, mcla_gpu_clouds and
  // mcla_gpu_pbr_sky, are in settings/generated/settings_gpu.h. ---
  REX_SETTING(bool, mcla_gpu_clouds_hide_vanilla, true,
              "Scale MCLA's built-in 2D procedural clouds using mcla_gpu_clouds_native_2d_opacity while volumetric clouds are active. Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_native_2d_opacity, 0.50,
              "Opacity multiplier for MCLA's native 2D procedural clouds when volumetric clouds are active (0.0 = hidden, 0.5 = half, 1.0 = full). Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_clouds_reflections, true,
              "Render 512x128 cloud panorama for RT reflections and car environment maps. Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_sun_occlusion, 1.00,
              "How strongly volumetric clouds occlude sun shafts (0.0 = none, 1.0 = default, 2.0 = strong). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_clouds_weather_auto, true,
              "Automatically drive cloud presets from MCLA's live engine weather weights (Nice/Cloudy/Stormy/Foggy). Live.", rex::kDebugOnly);
  REX_SETTING(rex::i32, mcla_gpu_clouds_weather_preset, 0,
              "Manual MCLA weather preset when weather_auto is false: 0=Nice, 1=Cloudy, 2=Stormy, 3=Foggy. Live.", rex::kDebugOnly);

  REX_SETTING(rex::f64, mcla_gpu_clouds_coverage, 1.00,
              "Global volumetric cloud coverage multiplier (0.0 to 2.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_density, 1.00,
              "Global volumetric cloud extinction/density multiplier (0.0 to 3.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_detail, 0.80,
              "Global volumetric cloud high-frequency Worley/curl erosion detail (0.0 to 2.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_wind_speed, 1.00,
              "Global volumetric cloud wind drift speed multiplier (0.0 to 5.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_evolution, 1.00,
              "Global volumetric cloud morph/billow evolution speed multiplier (0.0 to 3.0). Live.", rex::kDebugOnly);

  REX_SETTING(rex::f64, mcla_gpu_clouds_sun_intensity, 1.20,
              "Global volumetric cloud direct sun/moon scattering brightness (0.0 to 3.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_ambient_intensity, 1.20,
              "Global volumetric cloud sky/ambient fill light multiplier (0.0 to 3.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_silver_lining, 1.00,
              "Global volumetric cloud forward-scattering silver lining intensity (0.0 to 3.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_clouds_fog_blend, 1.00,
              "Global volumetric cloud aerial perspective / horizon fog multiplier (0.0 to 2.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::i32, mcla_gpu_clouds_march_steps, 0,
              "Volumetric cloud raymarch step count (0 = adaptive, or 16 to 96 manual override). Live.", rex::kDebugOnly);
  REX_SETTING(std::string, mcla_gpu_clouds_debug_view, "off",
              "Diagnostic view for volumetric clouds: off, march, hist, transmittance, pano. Live.", rex::kDebugOnly);

  // --- Physically Based Sky tuning (MCLA/GPU/Clouds/PBR Sky) ---
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_strength, 0.65,
              "PBR Sky blend strength between stock gradient (0.0) and physical sky (1.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_exposure, 0.80,
              "PBR Sky HDR brightness / dimming multiplier (0.1 to 2.0; lower values tame MCLA's bright HDR sky). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_blue_depth, 0.95,
              "PBR Sky cyan-to-deep-blue hue shift (0.0 = stock cyan-blue, 1.0 = deep cobalt/sapphire blue; leaves warm sunsets intact). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_palette, 0.50,
              "PBR Sky timecycle colour match (1.0 = exact MCLA zenith/horizon tint, 0.0 = pure physical colours at MCLA brightness). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_turbidity, 10.00,
              "PBR Sky aerosol/haze density (0.0 to 10.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_rayleigh, 1.25,
              "PBR Sky air density / Rayleigh scattering (0.0 to 4.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_ozone, 2.00,
              "PBR Sky ozone absorption for deep twilight blues (0.0 to 4.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_multiscatter, 2.00,
              "PBR Sky multiple scattering horizon lift (0.0 to 4.0). Live.", rex::kDebugOnly);
  REX_SETTING(rex::f64, mcla_gpu_pbr_sky_sun_glow, 0.85,
              "PBR Sky aerosol Mie forward-scattering tightness (0.0 to 0.95). Live.", rex::kDebugOnly);
  REX_SETTING(rex::i32, mcla_gpu_pbr_sky_steps, 12,
              "PBR Sky atmospheric integration steps (4 to 48). Live.", rex::kDebugOnly);
  REX_SETTING(rex::i32, mcla_gpu_pbr_sky_debug, 0,
              "PBR Sky debug view: 0=Off, 1=Physical colours, 2=Stock gradient, 3=Raw model. Live.", rex::kDebugOnly);

  // --- Per-Weather Presets matching MCLA's 4 engine weathers (Nice, Cloudy, Stormy, Foggy) ---
  //                      tag     label     l0min l0max l0alt  l0thk   l0ext l1min l1max  l1alt  l1thk  l1ext  sun  sky  amb  lum  wind  evo   sat  air  hgt
  DEFINE_WEATHER_SETTINGS(nice,   "Nice",   0.24, 0.24, 650.0,  600.0, 10.0, 0.00, 0.00,  700.0, 1300.0,  3.0, 1.6, 1.0, 0.9, 1.1, 55.0, 0.40, 1.00, 3.0,   0.0)
  DEFINE_WEATHER_SETTINGS(cloudy, "Cloudy", 0.00, 0.00, 800.0, 1100.0,  6.0, 0.50, 0.30,  400.0, 1500.0,  8.0, 1.3, 1.0, 1.0, 0.4, 55.0, 0.55, 2.00, 5.0, 250.0)
  DEFINE_WEATHER_SETTINGS(stormy, "Stormy", 0.00, 0.00, 500.0, 1000.0,  6.0, 0.89, 0.52,  500.0, 1700.0, 10.0, 1.5, 1.2, 1.0, 1.0, 55.0, 0.85, 2.00, 3.0,   0.0)
  DEFINE_WEATHER_SETTINGS(foggy,  "Foggy",  0.30, 0.42, 700.0, 1000.0, 10.0, 0.00, 0.00, 1650.0, 1300.0,  8.0, 1.0, 1.0, 1.0, 1.0, 50.0, 0.55, 2.00, 3.0,   0.0)
};

#undef DEFINE_WEATHER_SETTINGS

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
  // The clouds and the new sky come with 1.1. This version never draws them, whatever a settings file from Experimental asks for.
  constexpr bool kInThisVersion = false;
  const std::string raw_quality = kInThisVersion ? Lower(larecomp::settings::mcla_gpu_clouds.Get()) : "off";
  s.quality = ParseQuality(raw_quality);
  s.hide_vanilla_2d = o.mcla_gpu_clouds_hide_vanilla.Get();
  s.native_2d_opacity = std::clamp(static_cast<float>(o.mcla_gpu_clouds_native_2d_opacity.Get()), 0.0f, 1.0f);
  // Low quality disables cloud reflections (quarter res + no env panorama) per pause-menu tier spec.
  s.reflections = (raw_quality == "low") ? false : o.mcla_gpu_clouds_reflections.Get();
  s.sun_occlusion = std::clamp(static_cast<float>(o.mcla_gpu_clouds_sun_occlusion.Get()), 0.0f, 2.0f);

  s.weather_auto = o.mcla_gpu_clouds_weather_auto.Get();
  s.weather_preset = std::clamp(static_cast<int32_t>(o.mcla_gpu_clouds_weather_preset.Get()), 0, 3);

  s.coverage = std::clamp(static_cast<float>(o.mcla_gpu_clouds_coverage.Get()), 0.0f, 2.0f);
  s.density = std::clamp(static_cast<float>(o.mcla_gpu_clouds_density.Get()), 0.0f, 3.0f);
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

  s.pbr_sky_enable = kInThisVersion && larecomp::settings::mcla_gpu_pbr_sky.Get();
  s.pbr_sky_strength = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_strength.Get()), 0.0f, 1.0f);
  s.pbr_sky_exposure = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_exposure.Get()), 0.10f, 2.0f);
  s.pbr_sky_blue_depth = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_blue_depth.Get()), 0.0f, 1.0f);
  s.pbr_sky_palette = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_palette.Get()), 0.0f, 1.0f);
  s.pbr_sky_turbidity = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_turbidity.Get()), 0.0f, 10.0f);
  s.pbr_sky_rayleigh = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_rayleigh.Get()), 0.0f, 4.0f);
  s.pbr_sky_ozone = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_ozone.Get()), 0.0f, 4.0f);
  s.pbr_sky_multiscatter = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_multiscatter.Get()), 0.0f, 4.0f);
  s.pbr_sky_sun_glow = std::clamp(static_cast<float>(o.mcla_gpu_pbr_sky_sun_glow.Get()), 0.0f, 0.95f);
  s.pbr_sky_steps = std::clamp(static_cast<int32_t>(o.mcla_gpu_pbr_sky_steps.Get()), 4, 48);
  s.pbr_sky_debug = std::clamp(static_cast<int32_t>(o.mcla_gpu_pbr_sky_debug.Get()), 0, 3);

#define READ_WEATHER_SETTINGS(idx, tag) \
  do { \
    auto& p = s.presets[idx]; \
    p.l0_cov_min = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l0_cov_min.Get()), 0.0f, 1.0f); \
    p.l0_cov_max = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l0_cov_max.Get()), 0.0f, 1.0f); \
    p.l0_alt = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l0_alt.Get()), 100.0f, 6000.0f); \
    p.l0_thickness = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l0_thickness.Get()), 100.0f, 6000.0f); \
    p.l0_ext = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l0_ext.Get()), 0.1f, 20.0f); \
    p.l0_stratus = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l0_stratus.Get()), 0.0f, 1.0f); \
    p.l1_cov_min = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l1_cov_min.Get()), 0.0f, 1.0f); \
    p.l1_cov_max = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l1_cov_max.Get()), 0.0f, 1.0f); \
    p.l1_alt = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l1_alt.Get()), 100.0f, 6000.0f); \
    p.l1_thickness = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l1_thickness.Get()), 100.0f, 6000.0f); \
    p.l1_ext = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_l1_ext.Get()), 0.1f, 20.0f); \
    p.sun_mul = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_sun.Get()), 0.0f, 3.0f); \
    p.sky_mul = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_sky.Get()), 0.0f, 3.0f); \
    p.amb_mul = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_amb.Get()), 0.0f, 3.0f); \
    p.lum_mul = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_lum.Get()), 0.0f, 3.0f); \
    p.wind_speed = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_wind.Get()), 0.0f, 500.0f); \
    p.wind_evo = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_evo.Get()), 0.0f, 3.0f); \
    p.saturation = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_sat.Get()), 0.0f, 3.0f); \
    p.aerial_perspective = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_aerial.Get()), 0.0f, 5.0f); \
    p.height_offset = std::clamp(static_cast<float>(o.mcla_gpu_clouds_w_##tag##_height.Get()), -2000.0f, 4000.0f); \
  } while (0)

  READ_WEATHER_SETTINGS(0, nice);
  READ_WEATHER_SETTINGS(1, cloudy);
  READ_WEATHER_SETTINGS(2, stormy);
  READ_WEATHER_SETTINGS(3, foggy);

#undef READ_WEATHER_SETTINGS
  return s;
}

}  // namespace mcla::gpu::clouds

#pragma once
// ===========================================================================
// MCLA GPU renderer -- which visible settings need the contact composition pass
// ===========================================================================

#include <cstdint>
#include <string>
#include <string_view>

#include "car_rt_ao_rules.h"
#include "car_frame_rules.h"
#include "car_shadow_map_rules.h"
#include "city_rt_rules.h"
#include "contact_trace.h"
#include "gfx_preset.h"
#include "gpu_class.h"
#include "traffic_shadow.h"

namespace mcla::gpu::contact_pass {

enum class Level : uint8_t { kOff, kHigh, kUltra };

struct Rows {
  // Own setting values: ConfigValue::Get() returns temporary strings, and
  // retaining string_views here would leave the decision reading dangling data.
  std::string player_shadows = "off";  // mcla_gpu_car_shadow_map / PLAYER CAR SHADOWS
  std::string traffic_shadows = "off"; // mcla_gpu_traffic_shadows / TRAFFIC SHADOWS
  std::string city_sun = "off";         // mcla_gpu_rt_shadows / SUN SHADOWS RT
  std::string car_rt = "off";           // mcla_gpu_ao_rt / CAR OCCLUSION RT
  std::string ambient_occlusion = "off";
  std::string preset = "custom";
  gpu_class::GpuClass cls = gpu_class::GpuClass::kLow;
  gpu_class::RtTier rt_tier = gpu_class::RtTier::kNone;
  contact_trace::Blockers blockers = contact_trace::Blockers::kOff;
  double traffic_radius = 0.0;  // debug override; 0 uses the selected traffic row's radius
  int traffic_cars = 0;         // debug override; 0 uses the selected traffic row's count
  int traffic_cascades = 0;     // debug override; 0 uses all cascades
};

struct Decision {
  Level level = Level::kOff;
  bool map = false;
  bool city_sun = false;
  bool car_sun = false;
  bool under_vehicle = false;
  bool wanted = false;
  float under_vehicle_stand_aside = 0.0f;  // the stable radius where cascade and contact shadows do not overlap
};

constexpr Level Max(Level a, Level b) {
  return static_cast<uint8_t>(a) < static_cast<uint8_t>(b) ? b : a;
}

constexpr Level KeepMapLevelDuringDrain(Level active_terms, Level map_level, bool map_owns) {
  const Level held_map = map_owns ? map_level : Level::kOff;
  return Max(active_terms, held_map);
}

inline Decision Decide(const Rows& rows) {
  const car_shadow_map::Level player_level = car_shadow_map::Resolve(rows.cls, rows.player_shadows).level;
  const bool map = player_level != car_shadow_map::Level::kOff;
  const traffic_shadow::Mode traffic_mode = traffic_shadow::ModeFor(rows.traffic_shadows);
  const bool traffic = traffic_mode != traffic_shadow::Mode::kOff;
  const traffic_shadow::Limits traffic_limits = traffic_shadow::LimitsFor(
      traffic_mode, rows.traffic_radius, rows.traffic_cars, rows.traffic_cascades);
  const city_rt::Level city_level = city_rt::LevelForRung(rows.cls, rows.rt_tier,
                                                           city_rt::ParseChoice(rows.city_sun));

  std::string_view car_rt_text = rows.car_rt;
  if (car_rt_text == "auto") {
    gfx_preset::Preset preset = gfx_preset::Preset::kCustom;
    gfx_preset::Parse(rows.preset, &preset);
    car_rt_text = gfx_preset::CarAoAuto(preset, rows.ambient_occlusion == "rt");
  }
  const car_rt_ao::Setting car_setting = car_rt_ao::SettingOf(car_rt_text);
  const bool car_sun = rows.rt_tier != gpu_class::RtTier::kNone &&
                       (car_setting == car_rt_ao::Setting::kContact || car_setting == car_rt_ao::Setting::kBoth);
  // The under-car term belongs to TRAFFIC SHADOWS. The player's car's own map
  // remains controlled by PLAYER CAR SHADOWS, and this row must not darken it.
  const bool under_vehicle = traffic;
  // Use the configured mode radius, not the selector's per-frame cutoff. The contact pass runs
  // before the first cascade census publishes that cutoff; using it made the under-car term begin
  // at 12 m for one frame and then jump to the selected radius when TRAFFIC SHADOWS was enabled.
  // Staying outside the row's maximum radius makes activation deterministic and keeps the guest's
  // decal in that region. The extra player envelope covers the term's three-metre fade band.
  const float under_vehicle_stand_aside = traffic
      ? std::max(contact_trace::UnderCastDistance(traffic_limits.radius),
                 contact_trace::kPlayerCarStandAsideDistance)
      : 0.0f;
  const bool wanted = contact_trace::ContactPassWanted(map, city_level != city_rt::Level::kOff, car_sun,
                                                        under_vehicle, rows.blockers);

  Level level = Level::kOff;
  if (map) {
    level = Max(level, Level::kHigh);
  }
  if (traffic) level = Max(level, Level::kHigh);
  // Keep the raster-only path at high (the main preset's half-size contact
  // images). A traced sun term needs the full-resolution contact image.
  if (city_level != city_rt::Level::kOff || car_sun) level = Max(level, Level::kUltra);
  if (rows.blockers != contact_trace::Blockers::kOff) level = Max(level, Level::kHigh);
  return {level, map, city_level != city_rt::Level::kOff, car_sun, under_vehicle, wanted,
          under_vehicle_stand_aside};
}

constexpr float UnderVehicleWeight(const Decision& decision, bool sun_and_weather_active, bool can_tag_player_depth) {
  return decision.under_vehicle && sun_and_weather_active && can_tag_player_depth ? 1.0f : 0.0f;
}

constexpr bool PlayerDepthTagReady(bool stencil_available, uint32_t player_id, uint32_t stencil_mask) {
  const uint32_t player_bit = car_frame_rules::StencilIdBit(player_id);
  return stencil_available && player_bit != 0u && (stencil_mask & player_bit) != 0u;
}

}  // namespace mcla::gpu::contact_pass

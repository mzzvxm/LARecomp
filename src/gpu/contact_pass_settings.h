#pragma once

#include "contact_pass_rules.h"
#include "settings/generated/settings_gpu.h"

namespace mcla::gpu::contact_pass {

// Read the live settings at the boundary to the pure pass decision. Kept generic so the
// host test can use an isolated GPUSettings owner with the same setting types and defaults.
template <typename Settings>
Rows ReadRows(const Settings& settings, std::string_view ambient_occlusion, gpu_class::GpuClass cls,
              gpu_class::RtTier rt_tier) {
  return {
      .player_shadows = settings.mcla_gpu_car_shadow_map.Get(),
      .traffic_shadows = settings.mcla_gpu_traffic_shadows.Get(),
      .city_sun = settings.mcla_gpu_rt_shadows.Get(),
      .car_rt = settings.mcla_gpu_ao_rt.Get(),
      .ambient_occlusion = std::string(ambient_occlusion),
      .preset = settings.mcla_gpu_preset.Get(),
      .cls = cls,
      .rt_tier = rt_tier,
      .blockers = contact_trace::BlockersFor(settings.mcla_gpu_contact_blockers.Get()),
      .traffic_radius = settings.mcla_gpu_traffic_shadows_radius.Get(),
      .traffic_cars = settings.mcla_gpu_traffic_shadows_cars.Get(),
      .traffic_cascades = settings.mcla_gpu_traffic_shadows_cascades.Get(),
  };
}

template <typename Settings>
Decision DecideSettings(const Settings& settings, std::string_view ambient_occlusion, gpu_class::GpuClass cls,
                        gpu_class::RtTier rt_tier, const traffic_shadow::FrameSelection* frame = nullptr) {
  return Decide(WithTrafficFrame(ReadRows(settings, ambient_occlusion, cls, rt_tier), frame));
}

}  // namespace mcla::gpu::contact_pass

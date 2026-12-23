#pragma once

#include <array>
#include <string_view>

namespace larecomp::settings {

// Flat aliases kept so saved files and command lines can ignore settings removed from the registry.
inline constexpr std::array<std::string_view, 18> kRemovedNames = {
    "present_effect",
    "present_fsr_quality_mode",
    "present_cas_additional_sharpness",
    "present_fsr_sharpness_reduction",
    "present_fsr_max_upsampling_passes",
    "host_present_from_non_ui_thread",
    "mcla_gpu",
    "mcla_native_gfx_nocp",
    "mcla_gpu_car_mirror_rt",
    "mcla_gpu_car_mirror_rt_pixels",
    "mcla_gpu_car_mirror_rt_strength",
    "mcla_gpu_car_mirror_rt_world",
    "mcla_gpu_contact_shadows_legacy",
    "mcla_gpu_contact_shadows_strength",
    "mcla_gpu_contact_shadows_vehicles",
    "mcla_gpu_clouds_base_height",
    "mcla_gpu_clouds_thickness",
    "mcla_gpu_pbr_sky_hdr_limit",
};

}  // namespace larecomp::settings

#pragma once
// ===========================================================================
// MCLA GPU renderer -- volumetric clouds GPU constants layout
// ===========================================================================
// Matches byte offsets kO_* in src/gpu/hlsl/clouds_common.hlsli.

#include <cstddef>
#include <cstdint>

namespace mcla::gpu::clouds {

// Per-weather live F4 override block (5 float4s = 80 bytes per weather preset).
struct alignas(16) CloudWeatherPresetGpu {
  float v0[4];  // l0_cov_min, l0_cov_max, l0_alt, l0_thickness
  float v1[4];  // l0_ext, l1_cov_min, l1_cov_max, l1_alt
  float v2[4];  // l1_thickness, l1_ext, sun_mul, sky_mul
  float v3[4];  // amb_mul, lum_mul, wind_speed, wind_evo
  float v4[4];  // saturation, aerial_perspective, l0_stratus, height_offset
};
static_assert(sizeof(CloudWeatherPresetGpu) == 80);

struct alignas(16) CloudGpuConstants {
  float cam_pos[4];          // 0:   xyz = cam world pos (Y-up), w = cloud_evolution_phase
  float cam_right[4];        // 16:  xyz = cam right (Y-up), w = tan_half_fov_x
  float cam_up[4];           // 32:  xyz = cam up (Y-up), w = tan_half_fov_y
  float cam_fwd[4];          // 48:  xyz = cam forward (Y-up), w = cloud_time (seconds)
  float prev_vp[4][4];       // 64:  previous frame world->clip rows 0..3
  float sun_dir[4];          // 128: xyz = toward sun (Y-up), w = hdr_exposure
  float sun_col[4];          // 144: xyz = SunColor, w = hdr_sun_exposure
  float moon_dir[4];         // 160: xyz = toward moon (Y-up), w = moon_visibility
  float moon_col[4];         // 176: xyz = MoonColorConstant, w = wetness
  float sky_zenith[4];       // 192: xyz = SkyColor, w = azimuth_height
  float sky_az_west[4];      // 208: xyz = AzimuthColor, w = azimuth_strength
  float sky_az_east[4];      // 224: xyz = AzimuthColorEast, w = inscattering_range
  float cloud_col[4];        // 240: xyz = CloudColor, w = cloud_threshold
  float sunset_col[4];       // 256: xyz = SunsetColor, w = cloud_bias
  float top_cloud_col[4];    // 272: xyz = TopCloudColor, w = cloud_shadow_strength
  float fog_col[4];          // 288: xyz = SuperFogMaxColor, w = target_exp_bias_factor
  float weather_w0[4];       // 304: weights[0..3] (Clear, Fair, Cloudy, Rainy)
  float weather_w1[4];       // 320: x=weights[4] (Stormy), y=weights[5] (Overcast), z=motion_x, w=motion_y
  float shape_params[4];     // 336: x=coverage, y=density, z=unused, w=unused
  float detail_params[4];    // 352: x=detail, y=wind_speed, z=evolution, w=march_steps
  float light_params[4];     // 368: x=sun_intensity, y=ambient_intensity, z=silver_lining, w=fog_blend
  uint32_t noise_slots0[4];  // 384: noise_2d, curl_2d, cloud_types_2d, worley_bubbly (3D)
  uint32_t noise_slots1[4];  // 400: worley_swirley (3D), worley_noise (3D), flags, fog_opacity
  CloudWeatherPresetGpu weather_presets[6];  // 416: 6 x 80 = 480 bytes (Clear..Overcast)
  float pbr_sky0[4];                         // 896: x=enable, y=strength, z=palette, w=turbidity
  float pbr_sky1[4];                         // 912: x=rayleigh, y=ozone, z=multiscatter, w=sun_glow
  float pbr_sky2[4];                         // 928: x=unused, y=steps, z=debug_view, w=sky_lut_slot (as float bits)
  float pbr_sky3[4];                         // 944: x=exposure, y=blue_depth, z=unused, w=unused
  float cover_lin[4];                        // 960: the projection's depth rows (P22, P23, P32, P33)
  float cover_view[4];                       // 976: x=tan_half_fov_x, y=tan_half_fov_y, z=nearest cloud distance, w=unused
};

static_assert(offsetof(CloudGpuConstants, cam_pos) == 0);
static_assert(offsetof(CloudGpuConstants, cam_right) == 16);
static_assert(offsetof(CloudGpuConstants, cam_up) == 32);
static_assert(offsetof(CloudGpuConstants, cam_fwd) == 48);
static_assert(offsetof(CloudGpuConstants, prev_vp) == 64);
static_assert(offsetof(CloudGpuConstants, sun_dir) == 128);
static_assert(offsetof(CloudGpuConstants, sun_col) == 144);
static_assert(offsetof(CloudGpuConstants, moon_dir) == 160);
static_assert(offsetof(CloudGpuConstants, moon_col) == 176);
static_assert(offsetof(CloudGpuConstants, sky_zenith) == 192);
static_assert(offsetof(CloudGpuConstants, sky_az_west) == 208);
static_assert(offsetof(CloudGpuConstants, sky_az_east) == 224);
static_assert(offsetof(CloudGpuConstants, cloud_col) == 240);
static_assert(offsetof(CloudGpuConstants, sunset_col) == 256);
static_assert(offsetof(CloudGpuConstants, top_cloud_col) == 272);
static_assert(offsetof(CloudGpuConstants, fog_col) == 288);
static_assert(offsetof(CloudGpuConstants, weather_w0) == 304);
static_assert(offsetof(CloudGpuConstants, weather_w1) == 320);
static_assert(offsetof(CloudGpuConstants, shape_params) == 336);
static_assert(offsetof(CloudGpuConstants, detail_params) == 352);
static_assert(offsetof(CloudGpuConstants, light_params) == 368);
static_assert(offsetof(CloudGpuConstants, noise_slots0) == 384);
static_assert(offsetof(CloudGpuConstants, noise_slots1) == 400);
static_assert(offsetof(CloudGpuConstants, weather_presets) == 416);
static_assert(offsetof(CloudGpuConstants, pbr_sky0) == 896);
static_assert(offsetof(CloudGpuConstants, pbr_sky1) == 912);
static_assert(offsetof(CloudGpuConstants, pbr_sky2) == 928);
static_assert(offsetof(CloudGpuConstants, pbr_sky3) == 944);
static_assert(offsetof(CloudGpuConstants, cover_lin) == 960);
static_assert(offsetof(CloudGpuConstants, cover_view) == 976);
static_assert(sizeof(CloudGpuConstants) == 992);

}  // namespace mcla::gpu::clouds

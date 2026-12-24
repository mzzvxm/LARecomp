// MCLA GPU renderer -- volumetric clouds (clouds.h), RDR1 RealityFX engine adapter.
//
// Binding model (identical across D3D12, Vulkan, Metal, Android):
//   set 0  t0, space0   Texture2D<float4>[]   BindlessHeap: 2D noise + history/current/sky LUT targets
//   set 1  t0, space1   Texture3D<float4>[]   BindlessHeap: 3x 64x64x64 native 3D Worley noise volumes
//   set 2  s0, space2   SamplerState[]        BindlessHeap fixed samplers (0=LinearClamp, 1=LinearWrap, 2=PointClamp)
//   set 3  t0, space3   ByteAddressBuffer     CloudGpuConstants (uploaded once per frame)
//   set 4  u0, space4   RWTexture2D<float4>   Primary output (RGBA16F)
//          u1, space4   RWTexture2D<float2>   Secondary output (RG32F cloud depth; unused in resolve/pano)
//   push   b0, space5   CloudPush (32 bytes)

#ifndef MCLA_GPU_CLOUDS_COMMON_HLSLI
#define MCLA_GPU_CLOUDS_COMMON_HLSLI

#include "bindless_slots.hlsli"

Texture2D<float4> g_textures[] : register(t0, space0);
Texture3D<float4> g_textures_3d[] : register(t0, space1);
SamplerState g_samplers[] : register(s0, space2);
ByteAddressBuffer g_clouds : register(t0, space3);
#ifdef __spirv__
[[vk::image_format("rgba16f")]] RWTexture2D<float4> g_out0 : register(u0, space4);
[[vk::image_format("rg32f")]]   RWTexture2D<float2> g_out1 : register(u1, space4);
#else
RWTexture2D<float4> g_out0 : register(u0, space4);
RWTexture2D<float2> g_out1 : register(u1, space4);
#endif

struct CloudPush {
  // x: output width, y: output height, z: prev/input slot 0, w: prev/input slot 1
  uint4 dim_slots;
  // x: input slot 2, y: input slot 3, z: flags (bit 0 = reset history), w: frame index
  uint4 extra;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CloudPush> g_push;
#else
ConstantBuffer<CloudPush> g_push : register(b0, space5);
#endif

static const uint kSamplerLinearClamp = 0u;
static const uint kSamplerLinearWrap = 1u;
static const uint kSamplerPointClamp = 2u;

// Byte offsets into CloudGpuConstants (must match CloudGpuConstants in clouds_types.h).
static const uint kO_cam_pos        = 0u;    // float4: xyz = cam world pos (Y-up), w = cloud_evolution_phase
static const uint kO_cam_right      = 16u;   // float4: xyz = cam right (Y-up), w = tan_half_fov_x
static const uint kO_cam_up         = 32u;   // float4: xyz = cam up (Y-up), w = tan_half_fov_y
static const uint kO_cam_fwd        = 48u;   // float4: xyz = cam forward (Y-up), w = cloud_time (seconds)
static const uint kO_prev_vp0       = 64u;   // float4x4: previous frame world->clip (rows 0..3, row-vector v*M)
static const uint kO_prev_vp1       = 80u;
static const uint kO_prev_vp2       = 96u;
static const uint kO_prev_vp3       = 112u;
static const uint kO_sun_dir        = 128u;  // float4: xyz = toward sun (Y-up), w = hdr_exposure
static const uint kO_sun_col        = 144u;  // float4: xyz = SunColor, w = hdr_sun_exposure
static const uint kO_moon_dir       = 160u;  // float4: xyz = toward moon (Y-up), w = moon_visibility
static const uint kO_moon_col       = 176u;  // float4: xyz = MoonColorConstant, w = wetness
static const uint kO_sky_zenith     = 192u;  // float4: xyz = SkyColor, w = azimuth_height
static const uint kO_sky_az_west    = 208u;  // float4: xyz = AzimuthColor, w = azimuth_strength
static const uint kO_sky_az_east    = 224u;  // float4: xyz = AzimuthColorEast, w = inscattering_range
static const uint kO_cloud_col      = 240u;  // float4: xyz = CloudColor, w = cloud_threshold
static const uint kO_sunset_col     = 256u;  // float4: xyz = SunsetColor, w = cloud_bias
static const uint kO_top_cloud_col  = 272u;  // float4: xyz = TopCloudColor, w = cloud_shadow_strength
static const uint kO_fog_col        = 288u;  // float4: xyz = SuperFogMaxColor, w = fog_opacity
static const uint kO_weather_w0     = 304u;  // float4: weights[0..3] (Clear, Fair, Cloudy, Rainy)
static const uint kO_weather_w1     = 320u;  // float4: x=weights[4] (Stormy), y=weights[5] (Overcast), z=motion_x, w=motion_y
static const uint kO_shape_params   = 336u;  // float4: x=coverage, y=density, z=base_height, w=thickness
static const uint kO_detail_params  = 352u;  // float4: x=detail, y=wind_speed, z=evolution, w=march_steps
static const uint kO_light_params   = 368u;  // float4: x=sun_intensity, y=ambient_intensity, z=silver_lining, w=fog_blend
static const uint kO_noise_slots0   = 384u;  // uint4: noise_2d, curl_2d, cloud_types_2d, worley_bubbly (3D)
static const uint kO_noise_slots1   = 400u;  // uint4: worley_swirley (3D), worley_noise (3D), flags, reserved
static const uint kO_weather_presets = 416u; // 6 x 5 float4s = 480 bytes (live F4 per-weather overrides)
static const uint kO_pbr_sky0       = 896u;  // float4: enable, strength, palette, turbidity
static const uint kO_pbr_sky1       = 912u;  // float4: rayleigh, ozone, multiscatter, sun_glow
static const uint kO_pbr_sky2       = 928u;  // float4: hdr_limit, steps, debug_view, sky_lut_slot (as float bits)
static const uint kO_pbr_sky3       = 944u;  // float4: exposure, blue_depth, proj_shift_x (P20), proj_shift_y (P21)

float4 CloudF4(uint offset) { return asfloat(g_clouds.Load4(offset)); }
uint4  CloudU4(uint offset) { return g_clouds.Load4(offset); }
float4 CloudWeatherF4(uint preset, uint vec) { return CloudF4(kO_weather_presets + preset * 80u + vec * 16u); }

static const float kCloudFar = 1.0e6f;
static const float kPi = 3.14159265359f;

// Native hardware Texture3D (64x64x64) trilinear wrap sampler (single hardware fetch on D3D12/Vulkan/Metal).
float4 SampleVolume64Atlas(uint slot, float3 uvw) {
  return g_textures_3d[BindlessTexture3DIndex(slot)].SampleLevel(
      g_samplers[BindlessSamplerIndex(kSamplerLinearWrap)], uvw, 0.0f);
}

float4 SampleNoise2D(uint slot, float2 uv) {
  return g_textures[BindlessTexture2DIndex(slot)].SampleLevel(
      g_samplers[BindlessSamplerIndex(kSamplerLinearWrap)], uv, 0.0f);
}

// Reconstruct world-space view ray (Y-up) for screen UV in [0..1] (y=0 top).
// Includes MCLA's oblique frustum shift (P20, P21 in pbr_sky3.zw) so clouds stay glued to
// the skybox during high-speed camera shake and match ReprojectPrevUV identically.
float3 CloudRayFromUV(float2 uv) {
  const float4 r = CloudF4(kO_cam_right);
  const float4 u = CloudF4(kO_cam_up);
  const float4 f = CloudF4(kO_cam_fwd);
  const float4 p3 = CloudF4(kO_pbr_sky3);
  const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
  return normalize(f.xyz + r.xyz * ((ndc.x + p3.z) * r.w) + u.xyz * ((ndc.y + p3.w) * u.w));
}

// ============================================================================
// RealityFX RDR1 Volumetric Cloud Engine Adapter
// ============================================================================
#define RFX_RDR1_ENGINE 1
#define RFX_CLOUD_PASS 1
#define RFX_CLOUD_TEXTURES_DECLARED 1
#define RFX_CLOUD_TRANSMITTANCE_ONLY 1

#include "clouds_rdr1_presets.hlsli"

// Helper macros reading live F4 weather preset overrides (0=Clear, 1=Fair, 2=Cloudy, 3=Rainy, 4=Stormy, 5=Overcast)
// Per-preset macros below override the static defaults from clouds_rdr1_presets.hlsli.
#undef CLOUD_W_RDR_CLEAR_L0_COV_MIN
#undef CLOUD_W_RDR_CLEAR_L0_COV_MAX
#undef CLOUD_W_RDR_CLEAR_L0_ALT
#undef CLOUD_W_RDR_CLEAR_L0_THICKNESS
#undef CLOUD_W_RDR_CLEAR_L0_EXT
#undef CLOUD_W_RDR_CLEAR_L0_STRATUS
#undef CLOUD_W_RDR_CLEAR_L1_COV_MIN
#undef CLOUD_W_RDR_CLEAR_L1_COV_MAX
#undef CLOUD_W_RDR_CLEAR_L1_ALT
#undef CLOUD_W_RDR_CLEAR_L1_THICKNESS
#undef CLOUD_W_RDR_CLEAR_L1_EXT
#undef CLOUD_W_RDR_CLEAR_L0_SUN
#undef CLOUD_W_RDR_CLEAR_L0_SKY
#undef CLOUD_W_RDR_CLEAR_L0_AMB
#undef CLOUD_W_RDR_CLEAR_L0_LUM
#undef CLOUD_W_RDR_CLEAR_L1_SUN
#undef CLOUD_W_RDR_CLEAR_L1_SKY
#undef CLOUD_W_RDR_CLEAR_L1_AMB
#undef CLOUD_W_RDR_CLEAR_L1_LUM
#undef CLOUD_W_RDR_CLEAR_WIND
#undef CLOUD_W_RDR_CLEAR_EVO
#undef CLOUD_W_RDR_CLEAR_SAT
#undef CLOUD_W_RDR_CLEAR_AERIAL
#undef CLOUD_W_RDR_CLEAR_HEIGHT
#define CLOUD_W_RDR_CLEAR_L0_COV_MIN   CloudWeatherF4(0u, 0u).x
#define CLOUD_W_RDR_CLEAR_L0_COV_MAX   CloudWeatherF4(0u, 0u).y
#define CLOUD_W_RDR_CLEAR_L0_ALT       CloudWeatherF4(0u, 0u).z
#define CLOUD_W_RDR_CLEAR_L0_THICKNESS CloudWeatherF4(0u, 0u).w
#define CLOUD_W_RDR_CLEAR_L0_EXT       CloudWeatherF4(0u, 1u).x
#define CLOUD_W_RDR_CLEAR_L1_COV_MIN   CloudWeatherF4(0u, 1u).y
#define CLOUD_W_RDR_CLEAR_L1_COV_MAX   CloudWeatherF4(0u, 1u).z
#define CLOUD_W_RDR_CLEAR_L1_ALT       CloudWeatherF4(0u, 1u).w
#define CLOUD_W_RDR_CLEAR_L1_THICKNESS CloudWeatherF4(0u, 2u).x
#define CLOUD_W_RDR_CLEAR_L1_EXT       CloudWeatherF4(0u, 2u).y
#define CLOUD_W_RDR_CLEAR_L0_SUN       (0.50f * CloudWeatherF4(0u, 2u).z)
#define CLOUD_W_RDR_CLEAR_L0_SKY       (0.30f * CloudWeatherF4(0u, 2u).w)
#define CLOUD_W_RDR_CLEAR_L0_AMB       (0.55f * CloudWeatherF4(0u, 3u).x)
#define CLOUD_W_RDR_CLEAR_L0_LUM       (1.05f * CloudWeatherF4(0u, 3u).y)
#define CLOUD_W_RDR_CLEAR_L1_SUN       (1.50f * CloudWeatherF4(0u, 2u).z)
#define CLOUD_W_RDR_CLEAR_L1_SKY       (0.50f * CloudWeatherF4(0u, 2u).w)
#define CLOUD_W_RDR_CLEAR_L1_AMB       (0.40f * CloudWeatherF4(0u, 3u).x)
#define CLOUD_W_RDR_CLEAR_L1_LUM       (1.50f * CloudWeatherF4(0u, 3u).y)
#define CLOUD_W_RDR_CLEAR_WIND         CloudWeatherF4(0u, 3u).z
#define CLOUD_W_RDR_CLEAR_EVO          CloudWeatherF4(0u, 3u).w
#define CLOUD_W_RDR_CLEAR_SAT          CloudWeatherF4(0u, 4u).x
#define CLOUD_W_RDR_CLEAR_AERIAL       CloudWeatherF4(0u, 4u).y
#define CLOUD_W_RDR_CLEAR_L0_STRATUS   CloudWeatherF4(0u, 4u).z
#define CLOUD_W_RDR_CLEAR_HEIGHT       CloudWeatherF4(0u, 4u).w

#undef CLOUD_W_RDR_FAIR_L0_COV_MIN
#undef CLOUD_W_RDR_FAIR_L0_COV_MAX
#undef CLOUD_W_RDR_FAIR_L0_ALT
#undef CLOUD_W_RDR_FAIR_L0_THICKNESS
#undef CLOUD_W_RDR_FAIR_L0_EXT
#undef CLOUD_W_RDR_FAIR_L0_STRATUS
#undef CLOUD_W_RDR_FAIR_L1_COV_MIN
#undef CLOUD_W_RDR_FAIR_L1_COV_MAX
#undef CLOUD_W_RDR_FAIR_L1_ALT
#undef CLOUD_W_RDR_FAIR_L1_THICKNESS
#undef CLOUD_W_RDR_FAIR_L1_EXT
#undef CLOUD_W_RDR_FAIR_L0_SUN
#undef CLOUD_W_RDR_FAIR_L0_SKY
#undef CLOUD_W_RDR_FAIR_L0_AMB
#undef CLOUD_W_RDR_FAIR_L0_LUM
#undef CLOUD_W_RDR_FAIR_L1_SUN
#undef CLOUD_W_RDR_FAIR_L1_SKY
#undef CLOUD_W_RDR_FAIR_L1_AMB
#undef CLOUD_W_RDR_FAIR_L1_LUM
#undef CLOUD_W_RDR_FAIR_WIND
#undef CLOUD_W_RDR_FAIR_EVO
#undef CLOUD_W_RDR_FAIR_SAT
#undef CLOUD_W_RDR_FAIR_AERIAL
#undef CLOUD_W_RDR_FAIR_HEIGHT
#define CLOUD_W_RDR_FAIR_L0_COV_MIN    CloudWeatherF4(1u, 0u).x
#define CLOUD_W_RDR_FAIR_L0_COV_MAX    CloudWeatherF4(1u, 0u).y
#define CLOUD_W_RDR_FAIR_L0_ALT        CloudWeatherF4(1u, 0u).z
#define CLOUD_W_RDR_FAIR_L0_THICKNESS  CloudWeatherF4(1u, 0u).w
#define CLOUD_W_RDR_FAIR_L0_EXT        CloudWeatherF4(1u, 1u).x
#define CLOUD_W_RDR_FAIR_L1_COV_MIN    CloudWeatherF4(1u, 1u).y
#define CLOUD_W_RDR_FAIR_L1_COV_MAX    CloudWeatherF4(1u, 1u).z
#define CLOUD_W_RDR_FAIR_L1_ALT        CloudWeatherF4(1u, 1u).w
#define CLOUD_W_RDR_FAIR_L1_THICKNESS  CloudWeatherF4(1u, 2u).x
#define CLOUD_W_RDR_FAIR_L1_EXT        CloudWeatherF4(1u, 2u).y
#define CLOUD_W_RDR_FAIR_L0_SUN        (1.00f * CloudWeatherF4(1u, 2u).z)
#define CLOUD_W_RDR_FAIR_L0_SKY        (0.35f * CloudWeatherF4(1u, 2u).w)
#define CLOUD_W_RDR_FAIR_L0_AMB        (0.60f * CloudWeatherF4(1u, 3u).x)
#define CLOUD_W_RDR_FAIR_L0_LUM        (1.00f * CloudWeatherF4(1u, 3u).y)
#define CLOUD_W_RDR_FAIR_L1_SUN        (0.50f * CloudWeatherF4(1u, 2u).z)
#define CLOUD_W_RDR_FAIR_L1_SKY        (0.35f * CloudWeatherF4(1u, 2u).w)
#define CLOUD_W_RDR_FAIR_L1_AMB        (0.55f * CloudWeatherF4(1u, 3u).x)
#define CLOUD_W_RDR_FAIR_L1_LUM        (1.00f * CloudWeatherF4(1u, 3u).y)
#define CLOUD_W_RDR_FAIR_WIND          CloudWeatherF4(1u, 3u).z
#define CLOUD_W_RDR_FAIR_EVO           CloudWeatherF4(1u, 3u).w
#define CLOUD_W_RDR_FAIR_SAT           CloudWeatherF4(1u, 4u).x
#define CLOUD_W_RDR_FAIR_AERIAL        CloudWeatherF4(1u, 4u).y
#define CLOUD_W_RDR_FAIR_L0_STRATUS    CloudWeatherF4(1u, 4u).z
#define CLOUD_W_RDR_FAIR_HEIGHT        CloudWeatherF4(1u, 4u).w

#undef CLOUD_W_RDR_CLOUDY_L0_COV_MIN
#undef CLOUD_W_RDR_CLOUDY_L0_COV_MAX
#undef CLOUD_W_RDR_CLOUDY_L0_ALT
#undef CLOUD_W_RDR_CLOUDY_L0_THICKNESS
#undef CLOUD_W_RDR_CLOUDY_L0_EXT
#undef CLOUD_W_RDR_CLOUDY_L0_STRATUS
#undef CLOUD_W_RDR_CLOUDY_L1_COV_MIN
#undef CLOUD_W_RDR_CLOUDY_L1_COV_MAX
#undef CLOUD_W_RDR_CLOUDY_L1_ALT
#undef CLOUD_W_RDR_CLOUDY_L1_THICKNESS
#undef CLOUD_W_RDR_CLOUDY_L1_EXT
#undef CLOUD_W_RDR_CLOUDY_L0_SUN
#undef CLOUD_W_RDR_CLOUDY_L0_SKY
#undef CLOUD_W_RDR_CLOUDY_L0_AMB
#undef CLOUD_W_RDR_CLOUDY_L0_LUM
#undef CLOUD_W_RDR_CLOUDY_L1_SUN
#undef CLOUD_W_RDR_CLOUDY_L1_SKY
#undef CLOUD_W_RDR_CLOUDY_L1_AMB
#undef CLOUD_W_RDR_CLOUDY_L1_LUM
#undef CLOUD_W_RDR_CLOUDY_WIND
#undef CLOUD_W_RDR_CLOUDY_EVO
#undef CLOUD_W_RDR_CLOUDY_SAT
#undef CLOUD_W_RDR_CLOUDY_AERIAL
#undef CLOUD_W_RDR_CLOUDY_HEIGHT
#define CLOUD_W_RDR_CLOUDY_L0_COV_MIN   CloudWeatherF4(2u, 0u).x
#define CLOUD_W_RDR_CLOUDY_L0_COV_MAX   CloudWeatherF4(2u, 0u).y
#define CLOUD_W_RDR_CLOUDY_L0_ALT       CloudWeatherF4(2u, 0u).z
#define CLOUD_W_RDR_CLOUDY_L0_THICKNESS CloudWeatherF4(2u, 0u).w
#define CLOUD_W_RDR_CLOUDY_L0_EXT       CloudWeatherF4(2u, 1u).x
#define CLOUD_W_RDR_CLOUDY_L1_COV_MIN   CloudWeatherF4(2u, 1u).y
#define CLOUD_W_RDR_CLOUDY_L1_COV_MAX   CloudWeatherF4(2u, 1u).z
#define CLOUD_W_RDR_CLOUDY_L1_ALT       CloudWeatherF4(2u, 1u).w
#define CLOUD_W_RDR_CLOUDY_L1_THICKNESS CloudWeatherF4(2u, 2u).x
#define CLOUD_W_RDR_CLOUDY_L1_EXT       CloudWeatherF4(2u, 2u).y
#define CLOUD_W_RDR_CLOUDY_L0_SUN       (0.45f * CloudWeatherF4(2u, 2u).z)
#define CLOUD_W_RDR_CLOUDY_L0_SKY       (0.90f * CloudWeatherF4(2u, 2u).w)
#define CLOUD_W_RDR_CLOUDY_L0_AMB       (0.60f * CloudWeatherF4(2u, 3u).x)
#define CLOUD_W_RDR_CLOUDY_L0_LUM       (0.65f * CloudWeatherF4(2u, 3u).y)
#define CLOUD_W_RDR_CLOUDY_L1_SUN       (3.00f * CloudWeatherF4(2u, 2u).z)
#define CLOUD_W_RDR_CLOUDY_L1_SKY       (0.95f * CloudWeatherF4(2u, 2u).w)
#define CLOUD_W_RDR_CLOUDY_L1_AMB       (0.65f * CloudWeatherF4(2u, 3u).x)
#define CLOUD_W_RDR_CLOUDY_L1_LUM       (0.80f * CloudWeatherF4(2u, 3u).y)
#define CLOUD_W_RDR_CLOUDY_WIND         CloudWeatherF4(2u, 3u).z
#define CLOUD_W_RDR_CLOUDY_EVO          CloudWeatherF4(2u, 3u).w
#define CLOUD_W_RDR_CLOUDY_SAT          CloudWeatherF4(2u, 4u).x
#define CLOUD_W_RDR_CLOUDY_AERIAL       CloudWeatherF4(2u, 4u).y
#define CLOUD_W_RDR_CLOUDY_L0_STRATUS   CloudWeatherF4(2u, 4u).z
#define CLOUD_W_RDR_CLOUDY_HEIGHT       CloudWeatherF4(2u, 4u).w

#undef CLOUD_W_RDR_RAINY_L0_COV_MIN
#undef CLOUD_W_RDR_RAINY_L0_COV_MAX
#undef CLOUD_W_RDR_RAINY_L0_ALT
#undef CLOUD_W_RDR_RAINY_L0_THICKNESS
#undef CLOUD_W_RDR_RAINY_L0_EXT
#undef CLOUD_W_RDR_RAINY_L0_STRATUS
#undef CLOUD_W_RDR_RAINY_L1_COV_MIN
#undef CLOUD_W_RDR_RAINY_L1_COV_MAX
#undef CLOUD_W_RDR_RAINY_L1_ALT
#undef CLOUD_W_RDR_RAINY_L1_THICKNESS
#undef CLOUD_W_RDR_RAINY_L1_EXT
#undef CLOUD_W_RDR_RAINY_L0_SUN
#undef CLOUD_W_RDR_RAINY_L0_SKY
#undef CLOUD_W_RDR_RAINY_L0_AMB
#undef CLOUD_W_RDR_RAINY_L0_LUM
#undef CLOUD_W_RDR_RAINY_L1_SUN
#undef CLOUD_W_RDR_RAINY_L1_SKY
#undef CLOUD_W_RDR_RAINY_L1_AMB
#undef CLOUD_W_RDR_RAINY_L1_LUM
#undef CLOUD_W_RDR_RAINY_WIND
#undef CLOUD_W_RDR_RAINY_EVO
#undef CLOUD_W_RDR_RAINY_SAT
#undef CLOUD_W_RDR_RAINY_AERIAL
#undef CLOUD_W_RDR_RAINY_HEIGHT
#define CLOUD_W_RDR_RAINY_L0_COV_MIN    CloudWeatherF4(3u, 0u).x
#define CLOUD_W_RDR_RAINY_L0_COV_MAX    CloudWeatherF4(3u, 0u).y
#define CLOUD_W_RDR_RAINY_L0_ALT        CloudWeatherF4(3u, 0u).z
#define CLOUD_W_RDR_RAINY_L0_THICKNESS  CloudWeatherF4(3u, 0u).w
#define CLOUD_W_RDR_RAINY_L0_EXT        CloudWeatherF4(3u, 1u).x
#define CLOUD_W_RDR_RAINY_L1_COV_MIN    CloudWeatherF4(3u, 1u).y
#define CLOUD_W_RDR_RAINY_L1_COV_MAX    CloudWeatherF4(3u, 1u).z
#define CLOUD_W_RDR_RAINY_L1_ALT        CloudWeatherF4(3u, 1u).w
#define CLOUD_W_RDR_RAINY_L1_THICKNESS  CloudWeatherF4(3u, 2u).x
#define CLOUD_W_RDR_RAINY_L1_EXT        CloudWeatherF4(3u, 2u).y
#define CLOUD_W_RDR_RAINY_L0_SUN        (0.00f * CloudWeatherF4(3u, 2u).z)
#define CLOUD_W_RDR_RAINY_L0_SKY        (0.30f * CloudWeatherF4(3u, 2u).w)
#define CLOUD_W_RDR_RAINY_L0_AMB        (1.50f * CloudWeatherF4(3u, 3u).x)
#define CLOUD_W_RDR_RAINY_L0_LUM        (1.25f * CloudWeatherF4(3u, 3u).y)
#define CLOUD_W_RDR_RAINY_L1_SUN        (1.00f * CloudWeatherF4(3u, 2u).z)
#define CLOUD_W_RDR_RAINY_L1_SKY        (0.55f * CloudWeatherF4(3u, 2u).w)
#define CLOUD_W_RDR_RAINY_L1_AMB        (0.15f * CloudWeatherF4(3u, 3u).x)
#define CLOUD_W_RDR_RAINY_L1_LUM        (1.00f * CloudWeatherF4(3u, 3u).y)
#define CLOUD_W_RDR_RAINY_WIND          CloudWeatherF4(3u, 3u).z
#define CLOUD_W_RDR_RAINY_EVO           CloudWeatherF4(3u, 3u).w
#define CLOUD_W_RDR_RAINY_SAT           CloudWeatherF4(3u, 4u).x
#define CLOUD_W_RDR_RAINY_AERIAL        CloudWeatherF4(3u, 4u).y
#define CLOUD_W_RDR_RAINY_L0_STRATUS    CloudWeatherF4(3u, 4u).z
#define CLOUD_W_RDR_RAINY_HEIGHT        CloudWeatherF4(3u, 4u).w

#undef CLOUD_W_RDR_STORMY_L0_COV_MIN
#undef CLOUD_W_RDR_STORMY_L0_COV_MAX
#undef CLOUD_W_RDR_STORMY_L0_ALT
#undef CLOUD_W_RDR_STORMY_L0_THICKNESS
#undef CLOUD_W_RDR_STORMY_L0_EXT
#undef CLOUD_W_RDR_STORMY_L0_STRATUS
#undef CLOUD_W_RDR_STORMY_L1_COV_MIN
#undef CLOUD_W_RDR_STORMY_L1_COV_MAX
#undef CLOUD_W_RDR_STORMY_L1_ALT
#undef CLOUD_W_RDR_STORMY_L1_THICKNESS
#undef CLOUD_W_RDR_STORMY_L1_EXT
#undef CLOUD_W_RDR_STORMY_L0_SUN
#undef CLOUD_W_RDR_STORMY_L0_SKY
#undef CLOUD_W_RDR_STORMY_L0_AMB
#undef CLOUD_W_RDR_STORMY_L0_LUM
#undef CLOUD_W_RDR_STORMY_L1_SUN
#undef CLOUD_W_RDR_STORMY_L1_SKY
#undef CLOUD_W_RDR_STORMY_L1_AMB
#undef CLOUD_W_RDR_STORMY_L1_LUM
#undef CLOUD_W_RDR_STORMY_WIND
#undef CLOUD_W_RDR_STORMY_EVO
#undef CLOUD_W_RDR_STORMY_SAT
#undef CLOUD_W_RDR_STORMY_AERIAL
#undef CLOUD_W_RDR_STORMY_HEIGHT
#define CLOUD_W_RDR_STORMY_L0_COV_MIN   CloudWeatherF4(4u, 0u).x
#define CLOUD_W_RDR_STORMY_L0_COV_MAX   CloudWeatherF4(4u, 0u).y
#define CLOUD_W_RDR_STORMY_L0_ALT       CloudWeatherF4(4u, 0u).z
#define CLOUD_W_RDR_STORMY_L0_THICKNESS CloudWeatherF4(4u, 0u).w
#define CLOUD_W_RDR_STORMY_L0_EXT       CloudWeatherF4(4u, 1u).x
#define CLOUD_W_RDR_STORMY_L1_COV_MIN   CloudWeatherF4(4u, 1u).y
#define CLOUD_W_RDR_STORMY_L1_COV_MAX   CloudWeatherF4(4u, 1u).z
#define CLOUD_W_RDR_STORMY_L1_ALT       CloudWeatherF4(4u, 1u).w
#define CLOUD_W_RDR_STORMY_L1_THICKNESS CloudWeatherF4(4u, 2u).x
#define CLOUD_W_RDR_STORMY_L1_EXT       CloudWeatherF4(4u, 2u).y
#define CLOUD_W_RDR_STORMY_L0_SUN       (0.15f * CloudWeatherF4(4u, 2u).z)
#define CLOUD_W_RDR_STORMY_L0_SKY       (0.60f * CloudWeatherF4(4u, 2u).w)
#define CLOUD_W_RDR_STORMY_L0_AMB       (0.40f * CloudWeatherF4(4u, 3u).x)
#define CLOUD_W_RDR_STORMY_L0_LUM       (0.50f * CloudWeatherF4(4u, 3u).y)
#define CLOUD_W_RDR_STORMY_L1_SUN       (1.00f * CloudWeatherF4(4u, 2u).z)
#define CLOUD_W_RDR_STORMY_L1_SKY       (0.60f * CloudWeatherF4(4u, 2u).w)
#define CLOUD_W_RDR_STORMY_L1_AMB       (0.30f * CloudWeatherF4(4u, 3u).x)
#define CLOUD_W_RDR_STORMY_L1_LUM       (0.50f * CloudWeatherF4(4u, 3u).y)
#define CLOUD_W_RDR_STORMY_WIND         CloudWeatherF4(4u, 3u).z
#define CLOUD_W_RDR_STORMY_EVO          CloudWeatherF4(4u, 3u).w
#define CLOUD_W_RDR_STORMY_SAT          CloudWeatherF4(4u, 4u).x
#define CLOUD_W_RDR_STORMY_AERIAL       CloudWeatherF4(4u, 4u).y
#define CLOUD_W_RDR_STORMY_L0_STRATUS   CloudWeatherF4(4u, 4u).z
#define CLOUD_W_RDR_STORMY_HEIGHT       CloudWeatherF4(4u, 4u).w

#undef CLOUD_W_RDR_SNOWY_L0_COV_MIN
#undef CLOUD_W_RDR_SNOWY_L0_COV_MAX
#undef CLOUD_W_RDR_SNOWY_L0_ALT
#undef CLOUD_W_RDR_SNOWY_L0_THICKNESS
#undef CLOUD_W_RDR_SNOWY_L0_EXT
#undef CLOUD_W_RDR_SNOWY_L0_STRATUS
#undef CLOUD_W_RDR_SNOWY_L1_COV_MIN
#undef CLOUD_W_RDR_SNOWY_L1_COV_MAX
#undef CLOUD_W_RDR_SNOWY_L1_ALT
#undef CLOUD_W_RDR_SNOWY_L1_THICKNESS
#undef CLOUD_W_RDR_SNOWY_L1_EXT
#undef CLOUD_W_RDR_SNOWY_L0_SUN
#undef CLOUD_W_RDR_SNOWY_L0_SKY
#undef CLOUD_W_RDR_SNOWY_L0_AMB
#undef CLOUD_W_RDR_SNOWY_L0_LUM
#undef CLOUD_W_RDR_SNOWY_L1_SUN
#undef CLOUD_W_RDR_SNOWY_L1_SKY
#undef CLOUD_W_RDR_SNOWY_L1_AMB
#undef CLOUD_W_RDR_SNOWY_L1_LUM
#undef CLOUD_W_RDR_SNOWY_WIND
#undef CLOUD_W_RDR_SNOWY_EVO
#undef CLOUD_W_RDR_SNOWY_SAT
#undef CLOUD_W_RDR_SNOWY_AERIAL
#undef CLOUD_W_RDR_SNOWY_HEIGHT
#define CLOUD_W_RDR_SNOWY_L0_COV_MIN    CloudWeatherF4(5u, 0u).x
#define CLOUD_W_RDR_SNOWY_L0_COV_MAX    CloudWeatherF4(5u, 0u).y
#define CLOUD_W_RDR_SNOWY_L0_ALT        CloudWeatherF4(5u, 0u).z
#define CLOUD_W_RDR_SNOWY_L0_THICKNESS  CloudWeatherF4(5u, 0u).w
#define CLOUD_W_RDR_SNOWY_L0_EXT        CloudWeatherF4(5u, 1u).x
#define CLOUD_W_RDR_SNOWY_L1_COV_MIN    CloudWeatherF4(5u, 1u).y
#define CLOUD_W_RDR_SNOWY_L1_COV_MAX    CloudWeatherF4(5u, 1u).z
#define CLOUD_W_RDR_SNOWY_L1_ALT        CloudWeatherF4(5u, 1u).w
#define CLOUD_W_RDR_SNOWY_L1_THICKNESS  CloudWeatherF4(5u, 2u).x
#define CLOUD_W_RDR_SNOWY_L1_EXT        CloudWeatherF4(5u, 2u).y
#define CLOUD_W_RDR_SNOWY_L0_SUN        (0.59f * CloudWeatherF4(5u, 2u).z)
#define CLOUD_W_RDR_SNOWY_L0_SKY        (1.55f * CloudWeatherF4(5u, 2u).w)
#define CLOUD_W_RDR_SNOWY_L0_AMB        (0.75f * CloudWeatherF4(5u, 3u).x)
#define CLOUD_W_RDR_SNOWY_L0_LUM        (0.90f * CloudWeatherF4(5u, 3u).y)
#define CLOUD_W_RDR_SNOWY_L1_SUN        (0.59f * CloudWeatherF4(5u, 2u).z)
#define CLOUD_W_RDR_SNOWY_L1_SKY        (1.55f * CloudWeatherF4(5u, 2u).w)
#define CLOUD_W_RDR_SNOWY_L1_AMB        (0.75f * CloudWeatherF4(5u, 3u).x)
#define CLOUD_W_RDR_SNOWY_L1_LUM        (0.90f * CloudWeatherF4(5u, 3u).y)
#define CLOUD_W_RDR_SNOWY_WIND          CloudWeatherF4(5u, 3u).z
#define CLOUD_W_RDR_SNOWY_EVO           CloudWeatherF4(5u, 3u).w
#define CLOUD_W_RDR_SNOWY_SAT           CloudWeatherF4(5u, 4u).x
#define CLOUD_W_RDR_SNOWY_AERIAL        CloudWeatherF4(5u, 4u).y
#define CLOUD_W_RDR_SNOWY_L0_STRATUS    CloudWeatherF4(5u, 4u).z
#define CLOUD_W_RDR_SNOWY_HEIGHT        CloudWeatherF4(5u, 4u).w

// Live F4 Settings mapped into exact rfx_clouds.hlsli macro names (matching RealityRedemption.fx)
#define CLOUD_ENABLE              1.0f
#define CLOUD_COVER               CloudF4(kO_shape_params).x
#define CLOUD_EXTINCTION          CloudF4(kO_shape_params).y
#define CLOUD_SCALE               1.0f
#define CLOUD_DETAIL_SCALE        CloudF4(kO_detail_params).x
#define CLOUD_WIND_SPEED          CloudF4(kO_detail_params).y
#define CLOUD_CURL_STRENGTH       0.0f
#define CLOUD_TRANSLUCENCY        0.2f
#define CLOUD_VOLUME_SAMPLES      48.0f
#define CLOUD_RENDER_DISTANCE     100000.0f
#define CLOUD_SUN_POWER           CloudF4(kO_light_params).x
#define CLOUD_SKY_POWER           CloudF4(kO_light_params).y
#define CLOUD_MOON_POWER          1.2f
#define CLOUD_SILVER_LINING       CloudF4(kO_light_params).z
#define CLOUD_AERIAL_PERSPECTIVE  CloudF4(kO_light_params).w
#define CLOUD_TWILIGHT_GLOW       0.0f
#define CLOUD_TWILIGHT_SUN        1.0f
#define CLOUD_TWILIGHT_UNDERLIGHT 1.0f
#define CLOUD_SUN_MID_TINT        0.03f
#define CLOUD_NIGHT_LUMINANCE     1.0f

static const uint RDR1_CLOUD_MOTION_SLOT = 82u;

float rfx_terrain_height(float2 xy) { return -1.0e6f; }
uint  rfx_cloud_frame() { return g_push.extra.w; }

float4 rfx_state_f4(uint slot) {
  if (slot == RDR1_CLOUD_MOTION_SLOT) {
    const float4 w1 = CloudF4(kO_weather_w1);
    const float evo = CloudF4(kO_cam_pos).w;
    return float4(w1.z, w1.w, evo, 0.0f);
  }
  return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

// Maps RDR1 sky $Globals slots to MCLA's live xSkyhat telemetry in CloudGpuConstants.
float4 rfx_sky_g(uint idx) {
  if (idx == 12u) return float4(CloudF4(kO_sky_zenith).w, CloudF4(kO_sky_az_west).w, 0.0f, 0.0f);
  if (idx == 13u) return float4(CloudF4(kO_sky_az_east).xyz, CloudF4(kO_cloud_col).w);
  if (idx == 14u) return float4(CloudF4(kO_sunset_col).w, 0.0f, CloudF4(kO_sky_az_east).w, 0.0f);
  if (idx == 15u) return float4(CloudF4(kO_cloud_col).xyz, 0.0f);
  if (idx == 16u) return float4(CloudF4(kO_sunset_col).xyz, 0.0f);
  if (idx == 17u) return float4(CloudF4(kO_top_cloud_col).xyz, 0.0f);
  if (idx == 19u) return float4(0.0f, CloudF4(kO_moon_dir).w, 0.0f, 0.0f);
  if (idx == 20u) return float4(CloudF4(kO_sun_dir).xyz, 0.0f);
  if (idx == 22u) return float4(CloudF4(kO_sky_az_west).xyz, 0.0f);
  if (idx == 23u) return float4(CloudF4(kO_sky_zenith).xyz, 0.0f);
  if (idx == 24u) return float4(CloudF4(kO_sun_col).xyz, 0.0f);
  if (idx == 25u) return float4(0.0f, 0.0f, CloudF4(kO_sun_col).w, 0.0f);
  if (idx == 27u) return float4(CloudF4(kO_moon_dir).xyz, 0.0f);
  if (idx == 30u) return float4(CloudF4(kO_moon_col).xyz, 0.0f);
  if (idx == 31u) return float4(CloudF4(kO_sun_dir).w, 0.0f, 0.0f, 0.0f);
  return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

void rfx_rdr1_cloud_weights(float threshold, float bias, out float weights[6]) {
  const float4 w0 = CloudF4(kO_weather_w0);
  const float4 w1 = CloudF4(kO_weather_w1);
  weights[0] = w0.x;
  weights[1] = w0.y;
  weights[2] = w0.z;
  weights[3] = w0.w;
  weights[4] = w1.x;
  weights[5] = w1.y;
}

float3 rdr1_to_gta_zup(float3 v) { return float3(v.x, -v.z, v.y); }
float3 gta_zup_to_rdr1(float3 v) { return float3(v.x, v.z, -v.y); }

float rfx_sky_peak(float3 c) { return max(c.r, max(c.g, c.b)); }

float3 rfx_sky_shoulder(float3 color, float limit) {
  const float peak = rfx_sky_peak(color);
  const float knee = 0.65f * limit;
  if (peak <= knee) return color;
  const float span = max(limit - knee, 1e-4f);
  const float over = peak - knee;
  return color * ((knee + span * (over / (over + span))) / max(peak, 1e-6f));
}

float3 rfx_sky_rdr_gradient(float3 d, float3 skyCol, float3 azCol, float3 azEast, float azH, float azStr) {
  const float azimuthBlend = d.x * 0.5f + 0.5f;
  const float linearGrad = azStr * (1.0f - saturate(azH * d.y));
  const float expGrad = pow(saturate(linearGrad), 2.2f);
  return max(((azEast - skyCol) + ((azCol - azEast) * azimuthBlend)) * expGrad + skyCol, 0.0f);
}

float3 rfx_rdr1_sky_color(float3 cloud_dir_yup) {
  const float3 vd = normalize(float3(cloud_dir_yup.x, cloud_dir_yup.y, -cloud_dir_yup.z));
  const uint sky_lut_slot = CloudU4(kO_pbr_sky2).w;
  if (CloudF4(kO_pbr_sky0).x > 0.5f && sky_lut_slot != 0xFFFFFFFFu) {
    const float pano_u = frac(atan2(vd.x, -vd.z) * (1.0f / (2.0f * kPi)) + 0.5f);
    const float pano_v = saturate(1.0f - sqrt(saturate(vd.y)));
    return max(g_textures[BindlessTexture2DIndex(sky_lut_slot)].SampleLevel(
        g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], float2(pano_u, pano_v), 0.0f).rgb, 0.0f);
  }
  const float3 azEast = max(rfx_sky_g(13u).xyz, 0.0f);
  const float3 skyCol = max(rfx_sky_g(23u).xyz, 0.0f);
  const float3 azCol  = max(rfx_sky_g(22u).xyz, 0.0f);
  const float az_h   = max(rfx_sky_g(12u).x, 0.05f);
  const float az_str = max(rfx_sky_g(12u).y, 0.0f);
  return rfx_sky_rdr_gradient(vd, skyCol, azCol, azEast, az_h, az_str);
}

float3 rfx_rdr_sun_dir_gta() {
  const float3 s = rfx_sky_g(20u).xyz;
  return (dot(s, s) > 1e-6f) ? normalize(rdr1_to_gta_zup(s)) : float3(0.0f, 0.0f, 1.0f);
}

float3 rfx_rdr_moon_dir_gta() {
  const float3 mp = rfx_sky_g(27u).xyz;
  return (dot(mp, mp) > 1e-4f) ? normalize(rdr1_to_gta_zup(mp)) : float3(0.0f, 0.0f, 1.0f);
}

float3 rfx_rdr_sun_hdr() {
  const float3 sc      = max(rfx_sky_g(24u).xyz, 0.0f);
  const float3 top_col = max(rfx_sky_g(17u).xyz, 0.0f);
  const float3 sunset  = max(rfx_sky_g(16u).xyz, 0.0f);
  const float sun_y    = rfx_sky_g(20u).y;
  const float day      = smoothstep(-0.22f, -0.04f, sun_y);
  const float low      = 1.0f - smoothstep(-0.02f, 0.28f, sun_y);

  const float sc_max  = max(sc.r, max(sc.g, sc.b));
  const float3 sc_norm = (sc_max > 0.02f) ? (sc / sc_max) : float3(1.0f, 0.88f, 0.74f);
  const float top_max = max(top_col.r, max(top_col.g, top_col.b));
  const float3 top_norm = (top_max > 0.02f) ? (top_col / top_max) : sc_norm;
  const float set_max = max(sunset.r, max(sunset.g, sunset.b));
  const float3 set_norm = (set_max > 0.02f) ? (sunset / set_max) : float3(1.0f, 0.45f, 0.15f);

  const float3 day_tint = lerp(top_norm, sc_norm, 0.45f);
  const float3 tint = lerp(day_tint, set_norm, low * saturate(set_max * 1.5f + 0.35f));

  const float engine_lum = max(top_max, max(sc_max, set_max));
  const float intensity = lerp(0.18f, 0.26f, smoothstep(0.02f, 0.45f, sun_y)) * clamp(engine_lum * 1.25f, 0.55f, 1.10f);
  return max(tint * intensity * day, 0.0f);
}

float3 rfx_rdr_moon_col() {
  const float3 mc = max(rfx_sky_g(30u).xyz, 0.0f);
  const float mc_max = max(mc.r, max(mc.g, mc.b));
  const float3 mc_norm = (mc_max > 0.02f) ? (mc / mc_max) : float3(0.75f, 0.85f, 1.0f);
  const float3 night_sky = max(rfx_sky_g(23u).xyz, 0.0f);
  const float ns_max = max(night_sky.r, max(night_sky.g, night_sky.b));
  const float3 ns_tint = (ns_max > 0.005f) ? (night_sky / ns_max) : float3(0.50f, 0.72f, 1.0f);
  const float strength = saturate(mc_max * 0.28f);
  return lerp(mc_norm, ns_tint, 0.35f) * strength * 0.32f;
}

float3 rfx_rdr_ambient_col(float3 raw_col) {
  const float sun_y = rfx_sky_g(20u).y;
  const float night = 1.0f - smoothstep(-0.08f, 0.08f, sun_y);
  const float day_scale = lerp(0.55f, 0.36f, smoothstep(0.02f, 0.40f, sun_y));
  const float3 day_c = max(raw_col, 0.0f) * day_scale;

  const float3 sky_z = max(rfx_sky_g(23u).xyz, 0.0f);
  const float3 sky_h = max(lerp(rfx_sky_g(13u).xyz, rfx_sky_g(22u).xyz, 0.5f), 0.0f);
  const float3 night_src = max(raw_col, lerp(sky_z, sky_h, 0.35f));
  const float nl = dot(night_src, float3(0.2126f, 0.7152f, 0.0722f));
  const float3 night_sat = max(lerp(float3(nl, nl, nl), night_src, 1.85f), 0.0f);
  const float3 night_c = max(night_sat * 1.15f, float3(0.006f, 0.013f, 0.028f));

  return lerp(day_c, night_c, night);
}

float rfx_rdr_hdr_exposure() {
  return max(rfx_sky_g(31u).x, 0.001f);
}

#define GAME_SKY_TELEMETRY_AVAILABLE 1.0f
#define GAME_SKY_SUN_DIRECTION       rfx_rdr_sun_dir_gta()
#define GAME_SKY_SUN_POSITION        float3(0.0f, 0.0f, 0.0f)
#define GAME_SKY_SUN_COLOR_HDR       rfx_rdr_sun_hdr()
#define GAME_SKY_SUN_COLOR_SDR       max(rfx_sky_g(24u).xyz, 0.0f)
#define GAME_SKY_MOON_DIRECTION      rfx_rdr_moon_dir_gta()
#define GAME_SKY_MOON_POSITION       float3(0.0f, 0.0f, 0.0f)
#define GAME_SKY_MOON_COLOR          rfx_rdr_moon_col()
#define GAME_SKY_MOON_INTENSITY      saturate(rfx_sky_g(19u).y)
#define GAME_SKY_AZIMUTH_EAST        rfx_rdr_ambient_col(rfx_sky_g(22u).xyz)
#define GAME_SKY_AZIMUTH_WEST        rfx_rdr_ambient_col(rfx_sky_g(13u).xyz)
#define GAME_SKY_AZIMUTH_TRANS       rfx_rdr_ambient_col(lerp(rfx_sky_g(13u).xyz, rfx_sky_g(22u).xyz, 0.5f))
#define GAME_SKY_ZENITH_COLOR        rfx_rdr_ambient_col(rfx_sky_g(23u).xyz)
#define GAME_SKY_PLANE_PARAMS        float4(0.0f, 0.0f, 0.0f, 0.0f)
#define GAME_SKY_CLOUD_MID_COLOR     max(lerp(rfx_sky_g(15u).xyz, rfx_sky_g(17u).xyz, 0.5f), 0.0f)
#define GAME_SKY_CLOUD_SHADOW_COLOR  float3(0.0f, 0.0f, 0.0f)
#define GAME_SKY_STARFIELD_INTENSITY 0.0f
#define RFX_RDR1_CLOUD_TIME          CloudF4(kO_cam_fwd).w

#include "rfx_clouds.hlsli"

// ============================================================================
// RDR1 Native RAGE Palette Cloud Shading (direct port of rfx_rdr1_shade_clouds)
// ============================================================================
float4 rfx_rdr1_shade_clouds(float3 ray_rdr, float3 sky_bg, float4 march_res) {
  const float opacity = saturate(1.0f - march_res.a);
  if (opacity <= 1e-4f) return float4(0.0f, 0.0f, 0.0f, 1.0f);

  const float3 luma_w = float3(0.2126f, 0.7152f, 0.0722f);
  const float3 sun_dir_rdr = normalize(rfx_sky_g(20u).xyz + float3(1e-6f, 0.0f, 0.0f));
  const float sun_height = sun_dir_rdr.y;
  const float sun_cos = dot(ray_rdr, sun_dir_rdr);

  const float sun_up = smoothstep(-0.30f, 0.04f, sun_height);
  const float night = 1.0f - smoothstep(-0.28f, -0.04f, sun_height);
  const float twilight = 1.0f - night;
  const float grazing = (1.0f - smoothstep(0.0f, 0.30f, sun_height)) * twilight;

  const float sky_exposure = max(rfx_rdr_hdr_exposure(), 0.001f);
  const float cloud_sun_limit = lerp(7.0f, 1.35f, grazing);
  // MCLA's xSkyhat HDRSunExposure sits at ~0.10 even at midday (vs ~1.5-2.5 in RDR1).
  // Provide a gentle sun-elevation-scaled floor so daytime cumulus clouds get crisp 3D
  // billow shading without blowing out sunlit tops to flat white.
  const float mcla_sun_floor = lerp(0.25f, 0.55f, smoothstep(0.08f, 0.45f, sun_height));
  const float sun_exposure = rfx_sky_shoulder(max(rfx_sky_g(25u).z, mcla_sun_floor) * sky_exposure,
                                              cloud_sun_limit).x / sky_exposure;
  const float3 cloud_col_raw = max(rfx_sky_g(15u).xyz, 0.0f);
  const float3 sunset_col    = max(rfx_sky_g(16u).xyz, 0.0f);
  const float3 top_col_raw   = max(rfx_sky_g(17u).xyz, 0.0f);
  const float3 sun_col_raw   = max(rfx_sky_g(24u).xyz, 0.0f);
  const float  inscatter     = max(rfx_sky_g(14u).z, 0.0f);

  // When PBR Sky is active, let the calibrated PBR sky dome (which already carries the exact
  // palette, blue_depth, turbidity, and multiscatter mix) inspire cloud shadow/ambient colours
  // BEFORE cloud ambient saturation (sat_k) is applied so both systems work seamlessly in tandem.
  const uint sky_lut_slot = CloudU4(kO_pbr_sky2).w;
  const float pbr_active = (CloudF4(kO_pbr_sky0).x > 0.5f && sky_lut_slot != 0xFFFFFFFFu)
                               ? saturate(CloudF4(kO_pbr_sky0).y)
                               : 0.0f;
  float3 cloud_col_tinted = cloud_col_raw;
  float3 sky_amb_raw = max(sky_bg, 0.0f);
  if (pbr_active > 0.001f) {
    const float3 dome_a = g_textures[BindlessTexture2DIndex(sky_lut_slot)].SampleLevel(
        g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], float2(0.25f, 0.30f), 0.0f).rgb;
    const float3 dome_b = g_textures[BindlessTexture2DIndex(sky_lut_slot)].SampleLevel(
        g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], float2(0.75f, 0.30f), 0.0f).rgb;
    const float3 pbr_dome = max((dome_a + dome_b) * 0.5f, 0.0f);
    if (all(isfinite(pbr_dome))) {
      const float dome_luma = max(dot(pbr_dome, luma_w), 1e-4f);
      const float3 pbr_dome_hue = clamp(pbr_dome / dome_luma, 0.35f, 1.85f);
      cloud_col_tinted = cloud_col_raw * lerp(float3(1.0f, 1.0f, 1.0f), pbr_dome_hue, 0.55f * pbr_active * twilight);
      sky_amb_raw = lerp(sky_amb_raw, pbr_dome, 0.30f * pbr_active * twilight);
    }
  }

  const float sat_k = clamp(s_cloud_saturation, 0.0f, 3.0f);
  const float cloud_luma = dot(cloud_col_tinted, luma_w);
  const float3 cloud_col = max(lerp(float3(cloud_luma, cloud_luma, cloud_luma), cloud_col_tinted, sat_k), 0.0f);
  const float sky_luma = dot(sky_amb_raw, luma_w);
  const float3 sky_ambient = max(lerp(float3(sky_luma, sky_luma, sky_luma), sky_amb_raw, sat_k), 0.0f);

  const float3 mp = rfx_sky_g(27u).xyz;
  float moon_amount = 0.0f;
  float moon_cos = -1.0f;
  float3 moon_tint = float3(0.62f, 0.76f, 1.0f);
  if (dot(mp, mp) > 1e-4f) {
    const float3 md = normalize(mp);
    moon_cos = dot(ray_rdr, md);
    moon_amount = night * GAME_SKY_MOON_INTENSITY * smoothstep(-0.04f, 0.08f, md.y);
  }
  {
    const float3 mc = max(rfx_sky_g(30u).xyz, 0.0f);
    const float mc_l = dot(mc, luma_w);
    const float3 mc_norm = (mc_l > 1e-4f) ? (mc / mc_l) : float3(0.75f, 0.85f, 1.0f);
    const float3 night_sky_hue = (sky_luma > 1e-4f) ? (sky_ambient / sky_luma) : float3(0.45f, 0.72f, 1.0f);
    moon_tint = lerp(mc_norm, night_sky_hue, 0.42f);
  }

  const float sun_vis = sqrt(saturate(s_rfx_sun_visibility));
  const float moon_vis = sqrt(saturate(s_rfx_moon_visibility));
  const float key_vis = lerp(s_rfx_moon_visibility, s_rfx_sun_visibility, twilight);
  const float key_sqrt_vis = sqrt(saturate(key_vis));
  const float top = saturate(s_rfx_top_fraction);

  const float night_strength = lerp(0.55f, 0.80f, moon_amount * saturate(moon_cos * 0.5f + 0.5f));
  const float shadow = saturate(1.0f - key_vis) * lerp(night_strength, 1.0f, twilight);
  const float light = max(key_sqrt_vis * (1.0f - 0.6f * opacity) - 0.5f * shadow, 0.0f);

  const float sky_inscatter_k = clamp(s_rfx_sky_power * 2.0f, 0.0f, 6.0f);
  const float amb_scatter_k   = clamp(s_rfx_amb_power * 2.0f, 0.0f, 6.0f);

  const float3 body_base = cloud_col * lerp(1.15f, 1.0f, twilight);
  const float3 body_amb  = body_base * lerp(0.35f, 1.15f, saturate(amb_scatter_k * 0.65f))
                         + body_base * max(amb_scatter_k - 1.0f, 0.0f) * 0.35f;
  // Blend twilight warmth into sky ambient fill so thin wispy sunset edges dissolve into the
  // warm horizon glow, and keep a subtle night sky-ambient floor so night clouds never crush
  // to pitch-black cutouts against LA's hazy night sky & street-lamp cones.
  const float3 night_sky_floor = max(sky_ambient, float3(0.018f, 0.026f, 0.042f));
  const float3 sky_eff   = lerp(night_sky_floor, sky_ambient, twilight);
  const float3 sky_fill  = (sky_eff + sunset_col * (0.30f * grazing * sun_up)) * sky_inscatter_k * lerp(1.45f, 1.0f, twilight);
  const float sky_mix    = lerp(0.68f, lerp(0.35f, 0.48f, pbr_active), twilight);
  const float3 ambient_col = lerp(body_amb, sky_fill, sky_mix);
  const float shadow_att = min(shadow * lerp(0.55f, 0.38f, saturate(amb_scatter_k * 0.5f)), 0.72f);

  const float sun_col_luma = dot(sun_col_raw, luma_w);
  const float3 sun_col_tint = (sun_col_luma > 0.02f) ? (sun_col_raw / sun_col_luma) : float3(1.0f, 0.96f, 0.90f);
  const float3 stock_lit = max(top_col_raw + sunset_col * (0.40f * saturate(0.35f + 0.25f * sun_cos)), 0.0f);
  const float3 stock_tint = stock_lit / max(dot(stock_lit, luma_w), 1e-4f);
  const float has_sun_col = smoothstep(0.02f, 0.12f, sun_col_luma);
  const float tw_sun_k = clamp(CLOUD_TWILIGHT_SUN, 0.0f, 2.0f);
  // MCLA's midday SunColor register is warm-brown (0.09,0.06,0.02); keep high-sun daylight clean
  // neutral warm-white while preserving full golden-hour hue when the sun is low (grazing).
  const float3 daylight_tint = lerp(float3(1.0f, 0.98f, 0.94f), stock_tint, 0.45f);
  float3 sun_key_tint = lerp(daylight_tint, sun_col_tint, has_sun_col * saturate(lerp(0.15f, 0.85f * tw_sun_k, grazing)));
  if (CLOUD_SUN_MID_TINT > 0.001f) {
    const float3 mid_col = GAME_SKY_CLOUD_MID_COLOR;
    const float mid_l = dot(mid_col, luma_w);
    if (mid_l > 0.01f) {
      sun_key_tint = lerp(sun_key_tint, mid_col / mid_l, saturate(CLOUD_SUN_MID_TINT));
    }
  }

  const float moon_fwd_rim = pow(saturate(moon_cos), 6.0f) * moon_amount;
  const float sun_forward = saturate(sun_cos);
  const float key_forward = lerp(moon_fwd_rim, sun_forward * sun_forward, twilight);
  const float rim_light = lerp(light, sun_vis * (1.0f - 0.6f * opacity), grazing);
  const float near_horizon = 1.0f - smoothstep(0.0f, 0.26f, ray_rdr.y);
  const float horizon_rim = 1.0f + 0.95f * near_horizon * grazing;
  const float lining_cap = lerp(0.22f, 1.50f, grazing) * horizon_rim;
  const float silver = max(CLOUD_SILVER_LINING, 0.0f);
  const float effective_inscatter = max(inscatter, 0.55f * grazing);
  const float lining = min(effective_inscatter * silver * key_forward * rim_light * (1.0f + 1.8f * grazing) * horizon_rim,
                           lining_cap * max(silver, 1.0f));
  float3 body = ambient_col * max(1.0f - shadow_att, 0.22f);
  const float3 rim_col = lerp(moon_tint * 0.22f, sun_key_tint * max(sun_col_luma, 0.35f) * sun_exposure, twilight);

  // Final output is already premultiplied by opacity; avoid opacity^2.5 edge collapse that
  // would leave thin sunset/twilight rims darker than the warm sky behind them.
  const float density_w = lerp(0.55f, 1.0f, sqrt(opacity));
  const float sunset_scatter = exp(-(1.0f - sun_cos) * 4.0f) * 0.55f * grazing;
  const float sunset_direct = (0.30f + 0.25f * sun_cos) * (0.35f + 0.65f * sun_vis);
  const float under_mask = (1.0f - smoothstep(0.0f, 0.70f, top)) * grazing * max(CLOUD_TWILIGHT_UNDERLIGHT, 0.0f);
  const float sunset_glow = (max(sunset_direct, 0.10f) + sunset_scatter) * (1.0f + 0.55f * grazing) * 0.75f * max(CLOUD_TWILIGHT_GLOW, 0.0f);
  body += sunset_col * (sunset_glow + 0.45f * under_mask * (0.4f + 0.6f * sun_vis)) * density_w * (1.0f - 0.50f * shadow) * sun_up;

  // MCLA's TopCloudColor register can spike 5x (e.g. 0.25 -> 1.20+) during bright day/afternoon
  // hours, blowing sunlit cloud tops out to flat white. Soft-compress its luminance (hue-preserving,
  // knee 0.35 -> ceiling 0.75) only when the sun is up (sun_height 0.10..0.35) so dawn/dusk stays
  // completely untouched.
  const float raw_top_luma = dot(top_col_raw, luma_w);
  float3 top_col_comp = top_col_raw;
  if (raw_top_luma > 0.35f) {
    const float over = raw_top_luma - 0.35f;
    const float knee = 0.35f + (over * 0.40f) / (over + 0.40f);
    top_col_comp = top_col_raw * (knee / raw_top_luma);
  }
  const float3 top_col_eff = lerp(top_col_raw, top_col_comp, smoothstep(0.10f, 0.35f, sun_height));

  const float game_cloud = max(max(dot(top_col_eff, luma_w), max(cloud_luma, sun_col_luma * 0.65f)), 1e-3f);
  const float midday_scatter = lerp(0.55f, 1.15f, grazing);
  const float sun_scatter = (exp(-(1.0f - sun_cos) * 7.0f) * 0.55f + exp(-(1.0f - sun_cos) * 1.8f) * 0.25f) * midday_scatter;
  const float sun_diffuse = sun_vis * (1.0f - 0.40f * shadow);
  const float sun_illum = sun_scatter + 0.55f * sun_diffuse;
  const float tw_sun_boost = lerp(1.0f, max(tw_sun_k, 0.0f), grazing);
  const float3 direct_sun = sun_key_tint * (game_cloud * sun_exposure * s_rfx_sun_power * tw_sun_boost * sun_up * sun_illum
                                            * (0.35f + 0.65f * sun_vis) * (1.0f - 0.25f * opacity));
  const float3 solar_light = direct_sun + rim_col * (lining * twilight);
  const float3 lunar_rim = rim_col * (lining * night);
  const float rim_limit = lerp(1.25f, 0.50f, grazing) / sky_exposure;
  body += rfx_sky_shoulder(solar_light, rim_limit) + lunar_rim;

  const float3 moon_color = max(rfx_sky_g(30u).xyz, 0.0f);
  const float moon_color_strength = saturate(max(moon_color.r, max(moon_color.g, moon_color.b)) * 0.28f);
  const float moon_intensity = 0.22f * moon_amount * moon_color_strength * s_rfx_moon_power * max(CLOUD_MOON_POWER, 0.0f);
  const float moon_corona = exp(-(1.0f - moon_cos) * 28.0f);
  const float moon_halo   = exp(-(1.0f - moon_cos) * 5.5f);
  const float moon_hemi   = lerp(0.26f, 0.52f, saturate(moon_cos * 0.5f + 0.5f));
  const float moon_lit_vol = moon_vis * (1.0f - 0.45f * shadow) * lerp(0.55f, 1.15f, smoothstep(0.10f, 0.90f, top));
  const float moon_silver = moon_corona * (0.35f + 0.65f * (1.0f - 0.65f * opacity)) * (0.35f + 0.65f * moon_vis);
  const float moon_near   = moon_halo * moon_lit_vol;
  const float moon_distant = moon_hemi * moon_lit_vol;
  body += moon_tint * moon_intensity * (2.20f * moon_silver + 1.15f * moon_near + moon_distant);

  body = max(body, max(body_base * 0.14f, night_sky_floor * (0.38f * night)));

  const float look_down = max(smoothstep(0.0f, 0.35f, -ray_rdr.y), s_rfx_cam_above);
  const float top_w = lerp(0.45f, 0.65f, look_down);
  const float top_shape = lerp(smoothstep(0.10f, 1.0f, top), 1.0f, look_down);
  const float top_vis = lerp(key_sqrt_vis, smoothstep(0.35f, 1.0f, key_vis), look_down);
  const float top_luma = dot(top_col_eff, luma_w);
  const float day_top_lift = lerp(1.0f, 1.15f, smoothstep(0.08f, 0.45f, sun_height));
  float3 top_col = max(lerp(float3(top_luma, top_luma, top_luma), top_col_eff, sat_k), 0.0f) * lerp(1.0f, 1.15f, look_down) * day_top_lift;
  top_col = lerp(top_col, top_col * sun_key_tint, has_sun_col * grazing * 0.55f);
  const float top_effective_w = lerp(top_w, max(top_w, 0.72f), grazing * sun_vis);
  const float top_blend = top_shape * top_vis * lerp(0.35f, top_effective_w, twilight);
  float3 col = lerp(body, top_col, top_blend);

  const float base_w = 1.0f - smoothstep(0.0f, 0.65f, top);
  const float ao = 1.0f - min(0.30f * base_w * opacity, 0.85f);
  col *= ao;
  col *= max(s_rfx_lum_power, 0.0f);
  col *= lerp(1.0f, max(CLOUD_NIGHT_LUMINANCE, 0.0f), night);

  return float4(max(col, 0.0f) * opacity, march_res.a);
}

// ============================================================================
// Entry point called by clouds_march_cs and clouds_pano_cs
// ============================================================================
float4 MarchVolumetricClouds(float3 ray_yup, float2 pixel_pos, uint frame, int max_steps,
                             bool high_detail, bool apply_exposure, out float out_dist) {
  out_dist = kCloudFar;
  if (!(dot(ray_yup, ray_yup) > 0.0f)) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }
  const float3 ray_rdr = normalize(ray_yup);
  const float3 ray_gta = rdr1_to_gta_zup(ray_rdr);
  const float3 cam_gta = rdr1_to_gta_zup(CloudF4(kO_cam_pos).xyz);

  // Pass 0 when max_steps <= 0 so rfx_clouds.hlsli uses RDR1's full adaptive step budget per layer.
  const int step_override = high_detail
                                ? (max_steps <= 0 ? 0 : clamp(max_steps, 16, 96))
                                : 0;
  const float4 march_res = RenderSkyVolumetricClouds(
      pixel_pos, cam_gta, ray_gta, RFX_RDR1_CLOUD_TIME, 0.0f.xxx, step_override, -1.0f);

  if (march_res.a >= 1.0f - 1e-4f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  const float3 sky_bg = rfx_rdr1_sky_color(float3(ray_gta.x, ray_gta.z, ray_gta.y));
  float4 c = rfx_rdr1_shade_clouds(ray_rdr, sky_bg, march_res);
  c.rgb = max(c.rgb, 0.0f);
  c.a = saturate(c.a);
  if (any(isnan(c))) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  out_dist = (c.a < 0.999f) ? clamp(s_rfx_cloud_dist, 1.0f, kCloudFar) : kCloudFar;

  // RDR1 aerial perspective + MCLA native city-fog horizon blend (so low/distant clouds sit
  // cleanly behind MCLA's height fog and street-lamp cones instead of punching dark silhouettes).
  float air = rfx_aerial_transmittance(
      out_dist,
      float3(cam_gta.x, cam_gta.z, cam_gta.y),
      float3(ray_gta.x, ray_gta.z, ray_gta.y),
      s_cloud_aerial_perspective * max(CLOUD_AERIAL_PERSPECTIVE, 0.0f));
  const float horizon_w = 1.0f - smoothstep(0.02f, 0.25f, ray_rdr.y);
  const float fog_op = saturate(asfloat(CloudU4(kO_noise_slots1).w));
  const float3 fog_col = max(CloudF4(kO_fog_col).xyz, 0.0f);
  const float3 haze_col = lerp(sky_bg, max(sky_bg, fog_col), horizon_w * fog_op * 0.65f);
  air = lerp(lerp(1.0f, air, 0.65f), air * (1.0f - 0.35f * fog_op * horizon_w), horizon_w);
  c.rgb = c.rgb * air + haze_col * (1.0f - air) * (1.0f - c.a);

  if (!apply_exposure) {
    return float4(max(c.rgb, 0.0f), c.a);
  }

  const float exp_scale = rfx_rdr_hdr_exposure();
  float3 out_rgb = c.rgb * exp_scale;
  const float lum = dot(out_rgb, float3(0.2126f, 0.7152f, 0.0722f));
  if (lum > 0.95f) {
    const float over = lum - 0.95f;
    const float knee = 0.95f + (over * 0.35f) / (over + 0.35f);
    out_rgb *= knee / lum;
  }

  // Scale into MCLA's host R16G16B16A16_FLOAT target units (2^exp_bias, typically 16.0x).
  const float target_exp_bias = max(CloudF4(kO_fog_col).w, 0.001f);
  out_rgb *= target_exp_bias;

  return float4(max(out_rgb, 0.0f), c.a);
}

#endif  // MCLA_GPU_CLOUDS_COMMON_HLSLI

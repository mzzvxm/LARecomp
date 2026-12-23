// MCLA GPU renderer -- volumetric clouds (clouds.h), shared compute shader math & bindings.
//
// Binding model (identical to volumetrics_common.hlsli across D3D12, Vulkan, Metal, Android):
//   set 0  t0, space0   Texture2D<float4>[]   BindlessHeap: 6 noise textures + history/current cloud targets
//   set 1  s0, space1   SamplerState[]        BindlessHeap fixed samplers (0=LinearClamp, 1=LinearWrap, 2=PointClamp)
//   set 2  t0, space2   ByteAddressBuffer     CloudGpuConstants (uploaded once per frame)
//   set 3  u0, space3   RWTexture2D<float4>   Primary output (RGBA16F)
//          u1, space3   RWTexture2D<float2>   Secondary output (RG16F, cloud depth; unused in resolve/pano)
//   push   b0, space4   CloudPush (32 bytes)
//
// All 64x64x64 Worley noise volumes are stored as 512x512 2D 8x8 tile atlases so zero 3D descriptors
// are needed on any backend.

#ifndef MCLA_GPU_CLOUDS_COMMON_HLSLI
#define MCLA_GPU_CLOUDS_COMMON_HLSLI

#include "bindless_slots.hlsli"

Texture2D<float4> g_textures[] : register(t0, space0);
SamplerState g_samplers[] : register(s0, space1);
ByteAddressBuffer g_clouds : register(t0, space2);
#ifdef __spirv__
[[vk::image_format("rgba16f")]] RWTexture2D<float4> g_out0 : register(u0, space3);
[[vk::image_format("rg16f")]]   RWTexture2D<float2> g_out1 : register(u1, space3);
#else
RWTexture2D<float4> g_out0 : register(u0, space3);
RWTexture2D<float2> g_out1 : register(u1, space3);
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
ConstantBuffer<CloudPush> g_push : register(b0, space4);
#endif

static const uint kSamplerLinearClamp = 0u;
static const uint kSamplerLinearWrap = 1u;
static const uint kSamplerPointClamp = 2u;

// Byte offsets into CloudGpuConstants (must match CloudGpuConstants in clouds_types.h).
static const uint kO_cam_pos        = 0u;    // float4: xyz = cam world pos (Y-up), w = cloud_time (seconds)
static const uint kO_cam_right      = 16u;   // float4: xyz = cam right (Y-up), w = tan_half_fov_x
static const uint kO_cam_up         = 32u;   // float4: xyz = cam up (Y-up), w = tan_half_fov_y
static const uint kO_cam_fwd        = 48u;   // float4: xyz = cam forward (Y-up), w = frame_index (asfloat)
static const uint kO_prev_vp0       = 64u;   // float4x4: previous frame world->clip (rows 0..3)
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
static const uint kO_weather_w1     = 320u;  // float4: x=weights[4] (Stormy), y=weights[5] (Overcast), z=wind_x, w=wind_z
static const uint kO_shape_params   = 336u;  // float4: x=coverage, y=density, z=base_height, w=thickness
static const uint kO_detail_params  = 352u;  // float4: x=detail, y=wind_speed, z=evolution, w=march_steps
static const uint kO_light_params   = 368u;  // float4: x=sun_intensity, y=ambient_intensity, z=silver_lining, w=fog_blend
static const uint kO_noise_slots0   = 384u;  // uint4: noise_2d, curl_2d, cloud_types_2d, worley_bubbly
static const uint kO_noise_slots1   = 400u;  // uint4: worley_swirley, worley_noise, flags, reserved

float4 CloudF4(uint offset) { return asfloat(g_clouds.Load4(offset)); }
uint4  CloudU4(uint offset) { return g_clouds.Load4(offset); }

// --- 2D tile-atlas 3D Worley volume sampler (64x64x64 packed as 8x8 tiles of 64x64 in 512x512) ---
// Zero 3D descriptors needed; works identically on D3D12, Vulkan, Metal, and Android.
float4 SampleVolume64Atlas(uint slot, float3 uvw) {
  const Texture2D<float4> tex = g_textures[BindlessTexture2DIndex(slot)];
  const float3 p = frac(uvw);
  const float zf = p.z * 64.0f - 0.5f;
  const int z0i = (int(floor(zf)) % 64 + 64) % 64;
  const int z1i = (z0i + 1) % 64;
  const float fz = frac(zf);

  // Clamp inside each 64x64 tile by half a texel to prevent inter-tile bleed.
  const float2 tile_uv = (p.xy * 63.0f + 0.5f) * (1.0f / 512.0f);
  const float2 base0 = float2(float(z0i & 7), float(z0i >> 3)) * (64.0f / 512.0f);
  const float2 base1 = float2(float(z1i & 7), float(z1i >> 3)) * (64.0f / 512.0f);

  const float4 s0 = tex.SampleLevel(g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], base0 + tile_uv, 0.0f);
  const float4 s1 = tex.SampleLevel(g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], base1 + tile_uv, 0.0f);
  return lerp(s0, s1, fz);
}

float4 SampleNoise2D(uint slot, float2 uv) {
  return g_textures[BindlessTexture2DIndex(slot)].SampleLevel(
      g_samplers[BindlessSamplerIndex(kSamplerLinearWrap)], uv, 0.0f);
}

// --- Ray / planet / atmosphere helpers ---
static const float kPlanetRadius = 6371000.0f;
static const float kCloudFar = 1.0e6f;
static const float kPi = 3.14159265359f;

// Intersect ray (origin at y = cam_y above sea level, planet center at (0, -kPlanetRadius, 0))
// with sphere of radius R = kPlanetRadius + altitude. Returns hit distance (>0) or -1.
float RaySphereIntersect(float cam_y, float ray_y, float altitude) {
  const float r0 = kPlanetRadius + max(cam_y, 0.0f);
  const float rt = kPlanetRadius + altitude;
  const float b = r0 * ray_y;
  const float c = r0 * r0 - rt * rt;
  const float disc = b * b - c;
  if (disc < 0.0f) return -1.0f;
  const float s = sqrt(disc);
  const float t0 = -b - s;
  const float t1 = -b + s;
  if (t0 > 0.0f) return t0;
  return t1 > 0.0f ? t1 : -1.0f;
}

// Reconstruct world-space view ray (Y-up) for screen UV in [0..1] (y=0 top).
float3 CloudRayFromUV(float2 uv) {
  const float4 r = CloudF4(kO_cam_right);
  const float4 u = CloudF4(kO_cam_up);
  const float4 f = CloudF4(kO_cam_fwd);
  const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
  return normalize(f.xyz + r.xyz * (ndc.x * r.w) + u.xyz * (ndc.y * u.w));
}

// Interleaved gradient noise for per-pixel raymarch jitter.
float CloudIgn(float2 pos, uint frame) {
  const float2 p = pos + float2(float(frame & 63u) * 5.588238f, float((frame >> 2u) & 63u) * 3.141592f);
  return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

// --- MCLA / RDR1 6-weather cloud preset blend ---
// Presets: 0=Clear, 1=Fair, 2=Cloudy, 3=Rainy, 4=Stormy, 5=Overcast/Foggy
struct CloudWeatherParams {
  float coverage;
  float density;
  float cloud_type;    // 0=stratus, 0.5=stratocumulus, 1.0=cumulus/towering
  float anvil_top;
  float wind_scale;
  float saturation;
};

CloudWeatherParams EvalCloudWeather() {
  const float4 w0 = CloudF4(kO_weather_w0);
  const float4 w1 = CloudF4(kO_weather_w1);
  const float w[6] = {w0.x, w0.y, w0.z, w0.w, w1.x, w1.y};

  //                       Clear   Fair   Cloudy  Rainy  Stormy Overcast
  const float cov[6]   = { 0.24f, 0.44f,  0.66f,  0.80f, 0.90f,  0.76f };
  const float den[6]   = { 0.65f, 0.95f,  1.25f,  1.55f, 1.85f,  1.15f };
  const float typ[6]   = { 0.80f, 0.65f,  0.48f,  0.30f, 0.40f,  0.18f };
  const float anv[6]   = { 0.15f, 0.30f,  0.45f,  0.65f, 0.85f,  0.25f };
  const float wnd[6]   = { 0.70f, 1.00f,  1.30f,  1.80f, 2.50f,  0.85f };
  const float sat[6]   = { 1.05f, 1.00f,  0.90f,  0.78f, 0.72f,  0.80f };

  CloudWeatherParams o;
  o.coverage = 0.0f;
  o.density = 0.0f;
  o.cloud_type = 0.0f;
  o.anvil_top = 0.0f;
  o.wind_scale = 0.0f;
  o.saturation = 0.0f;
  [unroll] for (uint i = 0u; i < 6u; ++i) {
    o.coverage   += w[i] * cov[i];
    o.density    += w[i] * den[i];
    o.cloud_type += w[i] * typ[i];
    o.anvil_top  += w[i] * anv[i];
    o.wind_scale += w[i] * wnd[i];
    o.saturation += w[i] * sat[i];
  }
  const float4 shape = CloudF4(kO_shape_params);
  o.coverage = saturate(o.coverage * shape.x);
  o.density = max(o.density * shape.y, 0.0f);
  return o;
}

// --- Sky dome gradient matching MCLA xSkyhat ---
float3 EvalMclaSkyGradient(float3 ray_yup) {
  const float3 zen = max(CloudF4(kO_sky_zenith).xyz, 0.0f);
  const float3 az_w = max(CloudF4(kO_sky_az_west).xyz, 0.0f);
  const float3 az_e = max(CloudF4(kO_sky_az_east).xyz, 0.0f);
  const float az_h = max(CloudF4(kO_sky_zenith).w, 0.05f);
  const float az_str = max(CloudF4(kO_sky_az_west).w, 0.0f);
  const float3 hor = lerp(az_w, az_e, saturate(ray_yup.x * 0.5f + 0.5f));
  const float elev = saturate(ray_yup.y);
  const float h_mix = pow(1.0f - elev, max(1.0f / max(az_h, 0.15f), 1.5f));
  return lerp(zen, hor, saturate(h_mix * max(az_str, 0.65f)));
}

// Dual-lobe Henyey-Greenstein phase function (forward silver lining + soft backscatter).
float CloudPhase(float cos_theta, float silver_lining) {
  const float g1 = 0.72f;
  const float g2 = -0.25f;
  const float g1_2 = g1 * g1;
  const float g2_2 = g2 * g2;
  const float hg1 = (1.0f - g1_2) / (4.0f * kPi * pow(max(1.0f + g1_2 - 2.0f * g1 * cos_theta, 0.01f), 1.5f));
  const float hg2 = (1.0f - g2_2) / (4.0f * kPi * pow(max(1.0f + g2_2 - 2.0f * g2 * cos_theta, 0.01f), 1.5f));
  return lerp(hg2, hg1, saturate(0.55f + 0.25f * silver_lining));
}

float Remap(float v, float lo, float hi, float nlo, float nhi) {
  return nlo + (v - lo) * (nhi - nlo) / max(hi - lo, 1e-5f);
}

// --- Volumetric cloud density at world position p (Y-up, metres) ---
float SampleCloudDensity(float3 p, float h_frac, CloudWeatherParams wp, bool high_detail) {
  if (h_frac <= 0.0f || h_frac >= 1.0f) return 0.0f;

  const uint4 ns0 = CloudU4(kO_noise_slots0);
  const uint4 ns1 = CloudU4(kO_noise_slots1);
  const float cloud_time = CloudF4(kO_cam_pos).w;
  const float4 w1 = CloudF4(kO_weather_w1);
  const float4 det = CloudF4(kO_detail_params);

  // Wind drift + subtle vertical shear + evolution
  const float2 wind_dir = (dot(w1.zw, w1.zw) > 1e-5f) ? normalize(w1.zw) : float2(0.86f, 0.51f);
  const float wind_speed = 18.0f * wp.wind_scale * det.y;
  const float2 wind_off = wind_dir * (cloud_time * wind_speed) + wind_dir * (h_frac * 280.0f);
  const float evo = cloud_time * 0.0045f * det.z;

  // Macro weather/coverage field (2D noise.dds at 1/26000 m scale)
  const float2 macro_uv = (p.xz + wind_off * 0.65f) * (1.0f / 26000.0f);
  const float4 macro = SampleNoise2D(ns0.x, macro_uv);
  const float macro_cov = saturate(lerp(macro.r, macro.g, 0.45f) * 0.75f + wp.coverage * 0.75f - 0.18f);

  // Vertical height profile modulated by cloud_types.dds
  const float type_u = saturate(wp.cloud_type + (macro.b - 0.5f) * 0.35f);
  const float4 type_lut = g_textures[BindlessTexture2DIndex(ns0.z)].SampleLevel(
      g_samplers[kSamplerLinearClamp], float2(type_u, 1.0f - h_frac), 0.0f);
  const float height_grad = saturate(smoothstep(0.0f, 0.14f, h_frac) *
                                     smoothstep(1.0f, lerp(0.55f, 0.85f, wp.anvil_top), h_frac));
  const float height_shape = height_grad * lerp(0.65f, 1.15f, type_lut.r);

  // Base 3D Perlin-Worley shape from worley_noise_volume atlas
  const float3 base_uvw = float3((p.xz + wind_off) * (1.0f / 5200.0f), p.y * (1.0f / 3600.0f) + evo);
  const float4 base_n = SampleVolume64Atlas(ns1.y, base_uvw);
  const float low_fbm = base_n.g * 0.625f + base_n.b * 0.25f + base_n.a * 0.125f;
  float base_cloud = Remap(base_n.r, -(1.0f - low_fbm) * 0.65f, 1.0f, 0.0f, 1.0f);
  base_cloud = saturate(base_cloud * height_shape);

  // Apply coverage threshold
  float d = saturate(Remap(base_cloud, 1.0f - macro_cov, 1.0f, 0.0f, 1.0f));
  if (d <= 0.001f) return 0.0f;

  // High-frequency Worley bubbly/swirley + curl erosion
  if (high_detail && det.x > 0.01f) {
    const float2 curl_uv = (p.xz + wind_off * 1.1f) * (1.0f / 1800.0f);
    const float2 curl = (SampleNoise2D(ns0.y, curl_uv).xy * 2.0f - 1.0f) * 180.0f * (1.0f - h_frac);
    const float3 det_uvw = float3((p.xz + wind_off * 1.25f + curl) * (1.0f / 1350.0f),
                                  p.y * (1.0f / 1350.0f) - evo * 1.6f);
    const float bubbly = SampleVolume64Atlas(ns0.w, det_uvw).r;
    const float swirley = SampleVolume64Atlas(ns1.x, det_uvw * 1.35f).r;
    const float detail_fbm = lerp(bubbly, swirley, saturate(0.35f + 0.45f * (1.0f - h_frac)));
    const float erode = lerp(detail_fbm, 1.0f - detail_fbm, saturate(h_frac * 5.0f));
    d = saturate(Remap(d, erode * 0.34f * det.x, 1.0f, 0.0f, 1.0f));
  }

  return d * wp.density * 0.00115f;
}

// --- 5-step light march toward sun or moon ---
float CloudLightMarch(float3 p, float3 light_dir, float base_h, float thick_h, CloudWeatherParams wp) {
  float od = 0.0f;
  const float step_scales[5] = { 65.0f, 145.0f, 290.0f, 560.0f, 1100.0f };
  [unroll] for (int i = 0; i < 5; ++i) {
    const float dist = step_scales[i];
    const float3 sp = p + light_dir * dist;
    const float hf = (sp.y - base_h) / max(thick_h, 1.0f);
    if (hf > 0.0f && hf < 1.0f) {
      od += SampleCloudDensity(sp, hf, wp, i < 2) * (dist * 0.65f);
    }
  }
  // Dual-octave Beer-Lambert (direct + multi-scatter approximation)
  const float direct = exp(-od * 1.45f);
  const float multi  = exp(-od * 0.32f) * 0.55f;
  return saturate(max(direct, multi));
}

// --- Core raymarch along world ray_yup ---
// Returns premultiplied HDR cloud radiance (.rgb) and transmittance (.a), plus mean distance.
float4 MarchVolumetricClouds(float3 ray_yup, float2 pixel_pos, uint frame, int max_steps,
                             bool high_detail, out float out_dist) {
  out_dist = kCloudFar;
  if (ray_yup.y <= 0.002f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  const float4 shape = CloudF4(kO_shape_params);
  const float4 light_p = CloudF4(kO_light_params);
  const float3 cam_pos = CloudF4(kO_cam_pos).xyz;
  const float base_h = shape.z;
  const float top_h = shape.z + shape.w;

  const float t_start = RaySphereIntersect(cam_pos.y, ray_yup.y, base_h);
  const float t_end   = RaySphereIntersect(cam_pos.y, ray_yup.y, top_h);
  if (t_start < 0.0f || t_end <= t_start) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  // Cap horizon march distance to keep stepping crisp and fast.
  const float max_dist = min(t_end, 52000.0f);
  if (t_start >= max_dist) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  const CloudWeatherParams wp = EvalCloudWeather();
  if (wp.coverage <= 0.005f || wp.density <= 0.001f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  const float3 sun_dir = normalize(CloudF4(kO_sun_dir).xyz + float3(1e-6f, 0.0f, 0.0f));
  const float  hdr_exp = max(CloudF4(kO_sun_dir).w, 0.001f);
  const float3 sun_col = max(CloudF4(kO_sun_col).xyz, 0.0f);
  const float4 moon_d  = CloudF4(kO_moon_dir);
  const float3 moon_dir = normalize(moon_d.xyz + float3(1e-6f, 0.0f, 0.0f));
  const float3 moon_col = max(CloudF4(kO_moon_col).xyz, 0.0f);

  const float sun_height = sun_dir.y;
  const float night = 1.0f - smoothstep(-0.22f, -0.02f, sun_height);
  const float twilight = 1.0f - night;
  const float grazing = (1.0f - smoothstep(0.0f, 0.30f, sun_height)) * twilight;

  const float3 key_dir = (twilight > 0.15f) ? sun_dir : moon_dir;
  const float  key_cos = dot(ray_yup, key_dir);
  const float  phase   = CloudPhase(key_cos, light_p.z);

  // MCLA xSkyhat native RAGE palette (same timecycle registers as RDR1)
  const float3 luma_w = float3(0.2126f, 0.7152f, 0.0722f);
  const float3 sky_bg = EvalMclaSkyGradient(ray_yup);
  const float3 cloud_col_raw = max(CloudF4(kO_cloud_col).xyz, 0.0f);
  const float3 sunset_col    = max(CloudF4(kO_sunset_col).xyz, 0.0f);
  const float3 top_col_raw   = max(CloudF4(kO_top_cloud_col).xyz, 0.0f);

  const float cl = dot(cloud_col_raw, luma_w);
  const float3 cloud_col = lerp(float3(cl, cl, cl), cloud_col_raw, wp.saturation);
  const float sl = dot(sky_bg, luma_w);
  const float3 sky_amb = lerp(float3(sl, sl, sl), sky_bg, wp.saturation);

  // Key light color: day/twilight uses MCLA SunColor + SunsetColor; night uses MoonColorConstant + sky tint
  const float3 day_key = lerp(max(sun_col, top_col_raw), sunset_col * 1.45f + sun_col * 0.5f, grazing);
  const float3 night_key = max(moon_col, float3(0.22f, 0.32f, 0.50f)) * max(moon_d.w, 0.35f) * 0.45f;
  const float3 key_col = lerp(night_key, day_key, twilight) * light_p.x;

  const float3 amb_col = lerp(cloud_col, sky_amb, 0.45f) * light_p.y;
  const float3 top_col = max(top_col_raw, cloud_col * 1.15f);

  const int steps = clamp(max_steps, 16, 96);
  const float dt = (max_dist - t_start) / float(steps);
  const float jitter = CloudIgn(pixel_pos, frame);

  float transmittance = 1.0f;
  float3 radiance = 0.0f;
  float weighted_dist = 0.0f;
  float weight_sum = 0.0f;

  [loop] for (int i = 0; i < steps; ++i) {
    const float t = t_start + (float(i) + jitter) * dt;
    const float3 p = cam_pos + ray_yup * t;
    const float h_frac = (p.y - base_h) / max(shape.w, 1.0f);

    const float sigma = SampleCloudDensity(p, h_frac, wp, high_detail);
    if (sigma > 1e-6f) {
      const float step_od = sigma * dt;
      const float step_trans = exp(-step_od);
      const float light_vis = CloudLightMarch(p, key_dir, base_h, shape.w, wp);

      // Powder effect for dark sunlit edges + height-based ambient lift
      const float powder = 1.0f - exp(-step_od * 2.0f);
      const float direct_term = light_vis * lerp(0.55f, 1.0f, powder) * (0.45f + phase * 1.65f);
      const float3 scatter = lerp(amb_col * lerp(0.45f, 1.0f, h_frac), top_col, h_frac * 0.45f)
                           + key_col * direct_term;

      const float alpha = 1.0f - step_trans;
      radiance += transmittance * scatter * alpha;
      weighted_dist += transmittance * alpha * t;
      weight_sum += transmittance * alpha;
      transmittance *= step_trans;

      if (transmittance < 0.01f) {
        transmittance = 0.0f;
        break;
      }
    }
  }

  if (weight_sum > 1e-4f) {
    out_dist = weighted_dist / weight_sum;
  }

  // Horizon aerial perspective: blend distant clouds smoothly into MCLA's sky/fog gradient
  const float horiz_fade = smoothstep(0.005f, 0.095f, ray_yup.y);
  const float dist_fog = saturate((out_dist - 12000.0f) / 38000.0f) * saturate(light_p.w * 0.65f);
  const float3 fog_col = max(CloudF4(kO_fog_col).xyz, sky_bg);
  const float opacity = (1.0f - transmittance) * horiz_fade;
  if (opacity <= 1e-4f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  // Scale into MCLA's HDR scene exposure (matching xSkyhat oC0 = r0 * HDRExposure)
  float3 premult_rgb = lerp(radiance * horiz_fade, fog_col * opacity, dist_fog) * hdr_exp;
  premult_rgb = min(max(premult_rgb, 0.0f), 64.0f);
  return float4(premult_rgb, saturate(1.0f - opacity));
}

#endif  // MCLA_GPU_CLOUDS_COMMON_HLSLI

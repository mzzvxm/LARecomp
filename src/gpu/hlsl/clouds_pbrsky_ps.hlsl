// MCLA GPU renderer -- Physically Based Sky fullscreen & env-map MSAA composite (ps_6_0).
//
// Drawn with multiplicative blend (ZERO, SRC_COLOR) on RGB right BEFORE clouds_composite_ps
// (main view) and clouds_env_composite_ps (dual-paraboloid reflection env map).
// Multiplies sky samples (stored depth <= sky_eps) by the calibrated Hillaire 2020 PBR sky
// ratio, preserving MCLA's sun disc, moon, starfield, and native 2D clouds.

#include "host_pass_common.hlsli"
#include "host_pass_samplers.hlsli"

#ifndef PBRSKY_MS
#define PBRSKY_MS 0
#endif

struct PbrSkyPush {
  float4 cam_right;  // xyz = right, w = tan_half_fov_x
  float4 cam_up;     // xyz = up,    w = tan_half_fov_y
  float4 cam_fwd;    // xyz = fwd,   w = sky_eps
  uint4  slots;      // x = depth slot, y = sky_delta_lut slot, z = samples | (bit 16 = dual-paraboloid env), w = width | (height << 16)
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<PbrSkyPush> g_push;
#else
ConstantBuffer<PbrSkyPush> g_push : register(b0, space4);
#endif

static const float kTwoPi = 6.28318530718f;

float SkyOnlyCoverage(int2 p, float sky_eps) {
#if PBRSKY_MS
  const uint samples = max(g_push.slots.z & 0xFFFFu, 1u);
  const Texture2DMS<float4> depth_tex = g_textures_ms[BindlessTextureMSIndex(g_push.slots.x)];
  float sky = 0.0f;
  [loop] for (uint s = 0u; s < samples; ++s) {
    if (depth_tex.Load(p, s).r <= sky_eps) {
      sky += 1.0f;
    }
  }
  return sky / float(samples);
#else
  const float d = g_textures[BindlessTexture2DIndex(g_push.slots.x)].Load(int3(p, 0)).r;
  return d <= sky_eps ? 1.0f : 0.0f;
#endif
}

float4 main(float4 position : SV_Position) : SV_Target {
  const int2 pixel = int2(position.xy);
  const float sky_cov = SkyOnlyCoverage(pixel, g_push.cam_fwd.w);
  if (sky_cov <= 0.0f) {
    return float4(1.0f, 1.0f, 1.0f, 1.0f);
  }

  const float2 dim = float2(float(g_push.slots.w & 0xFFFFu), float(g_push.slots.w >> 16u));
  const float2 uv = position.xy / max(dim, 1.0f);
  float3 ray;
  if ((g_push.slots.z & 0x10000u) != 0u) {
    // Invert MCLA 512x256 dual-paraboloid UV (matches clouds_env_composite_ps.hlsl)
    const bool left = uv.x < 0.5f;
    const float px = left ? (uv.x - 0.25f) * 4.0f : (0.75f - uv.x) * 4.0f;
    const float py = (0.5f - uv.y) * 2.0f;
    const float r2 = px * px + py * py;
    if (r2 > 1.02f || py <= 0.0f) {
      return float4(1.0f, 1.0f, 1.0f, 1.0f);
    }
    const float inv = 1.0f / (1.0f + r2);
    ray = normalize(float3(2.0f * px * inv, 2.0f * py * inv,
                           (left ? -(1.0f - r2) : (1.0f - r2)) * inv));
  } else {
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    ray = normalize(g_push.cam_fwd.xyz
                    + g_push.cam_right.xyz * (ndc.x * g_push.cam_right.w)
                    + g_push.cam_up.xyz * (ndc.y * g_push.cam_up.w));
  }
  if (ray.y < -0.045f) {
    return float4(1.0f, 1.0f, 1.0f, 1.0f);
  }

  const float pano_u = frac(atan2(ray.x, -ray.z) / kTwoPi + 0.5f);
  const float pano_v = saturate(1.0f - sqrt(saturate(ray.y)));
  const float3 ratio = g_textures[BindlessTexture2DIndex(g_push.slots.y)].SampleLevel(
      g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], float2(pano_u, pano_v), 0.0f).rgb;
  const float horizon_fade = smoothstep(-0.045f, 0.0f, ray.y);
  const float3 tint = lerp(float3(1.0f, 1.0f, 1.0f), ratio, sky_cov * horizon_fade);
  return float4(tint, 1.0f);
}

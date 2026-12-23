// MCLA GPU renderer -- volumetric clouds dual-paraboloid environment map composite (ps_6_0).
//
// Drawn onto MCLA's 512x256 dual-paraboloid environment map (EDRAM tile 416, pitch 520)
// right before it resolves to 0x032E2000, with blend (ONE, SRC_ALPHA) on RGB.
// Automatically feeds volumetric clouds into:
//   - Vanilla car paint, chrome, bonnet, and window reflections (all 4 mip levels)
//   - 64x32 specular irradiance map (xSpecMapGen)
//   - RT reflections sky fallback (env_fallback.hlsli)

#include "host_pass_common.hlsli"
#include "host_pass_samplers.hlsli"

#ifndef CLOUDS_ENV_MS
#define CLOUDS_ENV_MS 0
#endif

struct CloudEnvPush {
  // x: env depth slot, y: cloud pano slot, z: host samples of env depth, w: unused
  uint4 slots;
  // x: env width, y: env height, z: sky depth eps, w: unused
  float4 sizes;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CloudEnvPush> g_push;
#else
ConstantBuffer<CloudEnvPush> g_push : register(b0, space4);
#endif

static const float kPi = 3.14159265359f;

float EnvSkyCoverage(int2 p, float sky_eps) {
#if CLOUDS_ENV_MS
  const uint samples = max(g_push.slots.z, 1u);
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
  const float2 uv = position.xy / max(g_push.sizes.xy, 1.0f);

  // Invert MCLA dual-paraboloid UV (env_fallback.hlsli EnvFallbackUv: -Z left, +Z right, +Y up)
  const bool left = uv.x < 0.5f;
  const float px = left ? (uv.x - 0.25f) * 4.0f : (0.75f - uv.x) * 4.0f;
  const float py = (0.5f - uv.y) * 2.0f;
  const float r2 = px * px + py * py;
  if (r2 > 1.02f || py <= 0.0f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  const float inv = 1.0f / (1.0f + r2);
  const float3 ray_yup = normalize(float3(2.0f * px * inv, 2.0f * py * inv,
                                          (left ? -(1.0f - r2) : (1.0f - r2)) * inv));
  if (ray_yup.y <= 0.002f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  const float sky_cov = EnvSkyCoverage(pixel, g_push.sizes.z);
  if (sky_cov <= 0.0f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  // Sample 512x128 upper-hemisphere cloud panorama & 256x128 PBR sky delta LUT
  const float pano_u = frac(atan2(ray_yup.x, -ray_yup.z) * (1.0f / (2.0f * kPi)) + 0.5f);
  const float pano_v = saturate(1.0f - sqrt(saturate(ray_yup.y)));
  float4 pano = float4(0.0f, 0.0f, 0.0f, 1.0f);
  if (g_push.slots.y != 0xFFFFFFFFu) {
    pano = g_textures[BindlessTexture2DIndex(g_push.slots.y)].SampleLevel(
        g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], float2(pano_u, pano_v), 0.0f);
  }
  float3 sky_delta = float3(0.0f, 0.0f, 0.0f);
  if (g_push.slots.w != 0xFFFFFFFFu) {
    sky_delta = g_textures[BindlessTexture2DIndex(g_push.slots.w)].SampleLevel(
        g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], float2(pano_u, pano_v), 0.0f).rgb;
  }

  const float fade = smoothstep(0.002f, 0.03f, ray_yup.y) * sky_cov;
  const float exp_ratio = max(g_push.sizes.w, 1e-4f);
  const float trans = saturate(pano.a);
  const float3 out_rgb = (sky_delta * trans + max(pano.rgb, 0.0f)) * exp_ratio * fade;
  return float4(out_rgb, lerp(1.0f, trans, fade));
}

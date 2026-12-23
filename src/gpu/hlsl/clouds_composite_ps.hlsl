// MCLA GPU renderer -- volumetric clouds, pass 4: composite onto main colour target (ps_6_0).
//
// Drawn at the mid-scene depth copy (0x078B0000) BEFORE SunShafts::RecordSky() and colour_post
// capture, with blend (ONE, SRC_ALPHA) on RGB:
//   dst.rgb = src.rgb + dst.rgb * src.a
//
// Only sky samples (stored depth <= far_eps) receive cloud blending; opaque geometry keeps
// transmittance 1.0 (untouched). On MSAA targets (CLOUDS_MS=1), sky coverage is averaged across
// all samples so building and tree silhouettes against clouds remain smoothly anti-aliased.

#include "host_pass_common.hlsli"
#include "host_pass_samplers.hlsli"

#ifndef CLOUDS_MS
#define CLOUDS_MS 0
#endif

struct CloudCompositePush {
  // x: main depth slot, y: cloud history slot, z: cloud pano slot (debug), w: flags
  // flags: bits 0..7 = sample count, bits 8..11 = debug view (0=off,1=march,2=hist,3=trans,4=pano)
  uint4 slots;
  // x: width, y: height, z: sky depth threshold (e.g. 1e-5), w: unused
  float4 sizes;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CloudCompositePush> g_push;
#else
ConstantBuffer<CloudCompositePush> g_push : register(b0, space4);
#endif

float SkyCoverage(int2 p, float sky_eps) {
#if CLOUDS_MS
  const uint samples = max(g_push.slots.w & 0xFFu, 1u);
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
  const uint debug_view = (g_push.slots.w >> 8u) & 0xFu;

  if (debug_view == 4u) {
    // Full-screen panorama debug view
    const float4 pano = g_textures[BindlessTexture2DIndex(g_push.slots.z)].SampleLevel(
        g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], uv, 0.0f);
    return float4(pano.rgb, 0.0f);
  }

  const float4 cloud = g_textures[BindlessTexture2DIndex(g_push.slots.y)].SampleLevel(
      g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], uv, 0.0f);

  if (debug_view == 1u || debug_view == 2u) {
    return float4(cloud.rgb, 0.0f);
  }
  if (debug_view == 3u) {
    const float t = saturate(cloud.a);
    return float4(t, t, t, 0.0f);
  }

  const float sky_cov = SkyCoverage(pixel, g_push.sizes.z);
  if (sky_cov <= 0.0f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  // Premultiplied blend scaled by MSAA sky coverage
  const float3 rgb = max(cloud.rgb, 0.0f) * sky_cov;
  const float trans = lerp(1.0f, saturate(cloud.a), sky_cov);
  return float4(rgb, trans);
}

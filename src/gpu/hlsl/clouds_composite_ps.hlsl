// MCLA GPU renderer -- volumetric clouds, pass 4: 3D depth-aware composite onto main colour target (ps_6_0).
//
// Drawn at the mid-scene depth copy (0x078B0000) BEFORE SunShafts::RecordSky() and colour_post
// capture, with blend (ONE, SRC_ALPHA) on RGB:
//   dst.rgb = src.rgb + dst.rgb * src.a
//
// Compares each sample's linear scene depth against the cloud's marched view-space distance (cloudZ)
// with a soft 15 m feather so:
//   - Sky pixels always receive full clouds.
//   - Buildings/palm trees in front of clouds cleanly occlude them (MSAA-antialiased).
//   - In noclip or MCLA's overhead sky/map camera looking down at Los Angeles, clouds in front of
//     the city render smoothly over the city and can be flown right through in 3D.

#include "host_pass_common.hlsli"
#include "host_pass_samplers.hlsli"

#ifndef CLOUDS_MS
#define CLOUDS_MS 0
#endif

struct CloudCompositePush {
  // x: main depth slot, y: cloud history slot, z: cloud depth slot (or pano slot when debug==4), w: flags
  // flags: bits 0..7 = sample count, bits 8..11 = debug view (0=off,1=march,2=hist,3=trans,4=pano)
  uint4 slots;
  // x: width, y: height, z: sky depth threshold (e.g. 1e-5), w: unused
  float4 sizes;
  // MCLA projection depth rows (P22, P23, P32, P33) for reverse-Z linear depth (matches ao_common.hlsli)
  float4 lin;
  // x: tan_half_fov_x, y: tan_half_fov_y, z: inv_exp_bias (for debug views), w: unused
  float4 lens;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CloudCompositePush> g_push;
#else
ConstantBuffer<CloudCompositePush> g_push : register(b0, space4);
#endif

static const float kCloudSkyDist = 1.0e8f;

float CloudLinearDepth(float stored, float sky_eps) {
  if (stored <= sky_eps) return kCloudSkyDist;
  const float ndc = 1.0f - saturate(stored);
  const float num = g_push.lin.z - ndc * g_push.lin.w;
  const float den = g_push.lin.x - ndc * g_push.lin.y;
  const float t = num / den;
  return (den != 0.0f && t > 0.0f && t < kCloudSkyDist) ? t : kCloudSkyDist;
}

float CloudDepthVisibility(int2 p, float sky_eps, float cloud_z) {
#if CLOUDS_MS
  const uint samples = max(g_push.slots.w & 0xFFu, 1u);
  const Texture2DMS<float4> depth_tex = g_textures_ms[BindlessTextureMSIndex(g_push.slots.x)];
  float vis = 0.0f;
  [loop] for (uint s = 0u; s < samples; ++s) {
    const float stored = depth_tex.Load(p, s).r;
    if (stored <= sky_eps) {
      vis += 1.0f;
    } else {
      const float pz = CloudLinearDepth(stored, sky_eps);
      vis += saturate((pz - cloud_z) / 15.0f);
    }
  }
  return vis / float(samples);
#else
  const float stored = g_textures[BindlessTexture2DIndex(g_push.slots.x)].Load(int3(p, 0)).r;
  if (stored <= sky_eps) return 1.0f;
  const float pz = CloudLinearDepth(stored, sky_eps);
  return saturate((pz - cloud_z) / 15.0f);
#endif
}

float4 main(float4 position : SV_Position) : SV_Target {
  const int2 pixel = int2(position.xy);
  const float2 uv = position.xy / max(g_push.sizes.xy, 1.0f);
  const uint debug_view = (g_push.slots.w >> 8u) & 0xFu;

  if (debug_view == 4u) {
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
    const float t = saturate(cloud.a) * max(g_push.lens.z, 1.0f);
    return float4(t, t, t, 0.0f);
  }

  if (cloud.a >= 0.9995f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  const float cloud_dist = g_textures[BindlessTexture2DIndex(g_push.slots.z)].SampleLevel(
      g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], uv, 0.0f).x;
  const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
  const float cos_fwd = rsqrt(1.0f + ndc.x * ndc.x * g_push.lens.x * g_push.lens.x
                                   + ndc.y * ndc.y * g_push.lens.y * g_push.lens.y);
  const float cloud_z = cloud_dist * cos_fwd;

  const float vis = CloudDepthVisibility(pixel, g_push.sizes.z, cloud_z);
  if (vis <= 0.001f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  // Premultiplied blend scaled by MSAA depth visibility
  const float3 rgb = max(cloud.rgb, 0.0f) * vis;
  const float trans = lerp(1.0f, saturate(cloud.a), vis);
  return float4(rgb, trans);
}

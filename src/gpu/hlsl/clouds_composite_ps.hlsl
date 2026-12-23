// MCLA GPU renderer -- volumetric clouds, pass 4: 3D depth-aware bilateral composite (ps_6_0).
//
// Drawn at the mid-scene depth copy (0x078B0000) BEFORE SunShafts::RecordSky() and colour_post
// capture, with blend (ONE, SRC_ALPHA) on RGB:
//   dst.rgb = src.rgb + dst.rgb * src.a
//
// Uses a 2x2 opacity-weighted cloud-distance upsample + per-sample MSAA 3D linear depth
// occlusion (soft 15 m feather) so:
//   - Sky pixels receive smooth, dither-free clouds.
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
  // x: render_w, y: render_h, z: march_w, w: march_h
  float4 sizes;
  // MCLA projection depth rows (P22, P23, P32, P33) for reverse-Z linear depth (matches ao_common.hlsli)
  float4 lin;
  // x: tan_half_fov_x, y: tan_half_fov_y, z: hdr_exposure, w: exp_factor (2^exp_bias)
  float4 lens;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CloudCompositePush> g_push;
#else
ConstantBuffer<CloudCompositePush> g_push : register(b0, space4);
#endif

static const float kCloudSkyDist = 1.0e8f;
static const float kCloudSkyEps  = 1.0e-5f;

float3 ApplyCloudExposure(float3 pre_exp_rgb) {
  float3 out_rgb = max(pre_exp_rgb, 0.0f) * max(g_push.lens.z, 0.001f);
  const float lum = dot(out_rgb, float3(0.2126f, 0.7152f, 0.0722f));
  // Soft MCLA HDR highlight shoulder (starts at 0.48, approaches 0.82) so sunlit cloud tops
  // preserve 3D billow shading instead of clipping MCLA's tonemapper into solid white blobs.
  if (lum > 0.48f) {
    const float over = lum - 0.48f;
    const float knee = 0.48f + (over * 0.34f) / (over + 0.34f);
    out_rgb *= knee / lum;
  }
  return out_rgb * max(g_push.lens.w, 0.001f);
}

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

  const Texture2D<float4> cloud_tex = g_textures[BindlessTexture2DIndex(g_push.slots.y)];
  const Texture2D<float4> cdepth_tex = g_textures[BindlessTexture2DIndex(g_push.slots.z)];

  if (debug_view == 1u || debug_view == 2u) {
    const float4 dbg = cloud_tex.SampleLevel(g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], uv, 0.0f);
    return float4(ApplyCloudExposure(dbg.rgb), 0.0f);
  }
  if (debug_view == 3u) {
    const float4 dbg = cloud_tex.SampleLevel(g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], uv, 0.0f);
    const float t = saturate(dbg.a) * max(g_push.lens.w, 1.0f);
    return float4(t, t, t, 0.0f);
  }

  // 2x2 bilinear upsample with opacity-weighted cloud distance (matches rdr1_cloud_composite)
  const int2 dim = max(int2(g_push.sizes.zw + 0.5f), int2(1, 1));
  const float2 tc = uv * float2(dim) - 0.5f;
  const int2 base = int2(floor(tc));
  const float2 frac_xy = tc - float2(base);

  float4 cloud = 0.0f;
  float wsum = 0.0f;
  float dsum = 0.0f;
  float dw = 0.0f;
  float dmin = 1.0e6f;
  [unroll] for (int k = 0; k < 4; ++k) {
    const int2 off = int2(k & 1, k >> 1);
    const int3 q = int3(clamp(base + off, int2(0, 0), dim - 1), 0);
    const float w = (off.x != 0 ? frac_xy.x : 1.0f - frac_xy.x) *
                    (off.y != 0 ? frac_xy.y : 1.0f - frac_xy.y) + 1e-4f;
    const float4 s = cloud_tex.Load(q);
    const float d = cdepth_tex.Load(q).x;
    cloud += s * w;
    wsum += w;
    const float ow = w * saturate(1.0f - s.a) * ((d < 5.0e5f) ? 1.0f : 0.0f);
    dsum += d * ow;
    dw += ow;
    dmin = min(dmin, d);
  }
  cloud /= max(wsum, 1e-8f);
  cloud.rgb = max(cloud.rgb, 0.0f);
  cloud.a = saturate(cloud.a);
  if (any(isnan(cloud)) || cloud.a >= 0.9995f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  const float cloud_dist = (dw > 1e-6f) ? (dsum / dw) : dmin;
  const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
  const float cos_fwd = rsqrt(1.0f + ndc.x * ndc.x * g_push.lens.x * g_push.lens.x
                                   + ndc.y * ndc.y * g_push.lens.y * g_push.lens.y);
  const float cloud_z = cloud_dist * cos_fwd;

  const float vis = CloudDepthVisibility(pixel, kCloudSkyEps, cloud_z);
  if (vis <= 0.001f) {
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
  }

  // Apply RDR1 native HDR exposure + 0.95 safety shoulder + MCLA target exp_bias AFTER temporal resolve
  const float3 rgb = ApplyCloudExposure(cloud.rgb) * vis;
  const float trans = lerp(1.0f, cloud.a, vis);
  return float4(rgb, trans);
}

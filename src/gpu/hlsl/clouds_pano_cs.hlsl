// MCLA GPU renderer -- volumetric clouds, pass 3: 512x128 upper-hemisphere panorama (cs_6_0).
// Used for RT reflections, car environment maps, and solar-cone sun-shaft occlusion.
// Mapping matches rdr1_cloud_common.hlsli:
//   u in [0..1] -> azimuth angle around Y-up
//   v in [0..1] -> elevation via y = (1 - v)^2 (higher resolution near horizon)

#define RFX_CLOUD_PANORAMA 1
#include "clouds_common.hlsli"

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  const uint2 dim = g_push.dim_slots.xy;
  if (tid.x >= dim.x || tid.y >= dim.y) {
    return;
  }

  const float2 uv = (float2(tid.xy) + 0.5f) / float2(dim);
  const float az = (uv.x - 0.5f) * (2.0f * kPi);
  const float elev_y = (1.0f - uv.y) * (1.0f - uv.y);
  const float r_xz = sqrt(max(1.0f - elev_y * elev_y, 0.0f));
  const float3 ray_yup = float3(sin(az) * r_xz, elev_y, -cos(az) * r_xz);

  float dummy_dist = kCloudFar;
  // Uses RDR1's adaptive RFX_CLOUD_PANORAMA budget (step_override = 0) with full HDR exposure + exp_bias
  const float4 cur = MarchVolumetricClouds(ray_yup, float2(tid.xy), g_push.extra.w, 0, false, true, dummy_dist);

  const bool reset = (g_push.extra.z & 1u) != 0u;
  if (reset) {
    g_out0[tid.xy] = cur;
    return;
  }

  const Texture2D<float4> prev_tex = g_textures[BindlessTexture2DIndex(g_push.dim_slots.z)];
  const float4 prev = prev_tex.Load(int3(tid.xy, 0));
  // Bit 1 indicates 2-frame amortized updates: 1 - (1 - 0.12)^2 = 0.2256 preserves convergence rate.
  const float blend = (g_push.extra.z & 2u) != 0u ? 0.2256f : 0.12f;
  g_out0[tid.xy] = all(isfinite(prev)) ? lerp(prev, cur, blend) : cur;
}

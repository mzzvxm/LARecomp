// MCLA GPU renderer -- volumetric clouds, pass 2: temporal resolve (cs_6_0).
// Reprojects the marched cloud point into the previous frame's clip space and
// blends with CloudPrevHist using a 3x3 neighborhood variance clamp.

#include "clouds_common.hlsli"

bool ReprojectPrevUV(float3 world_yup, out float2 prev_uv) {
  prev_uv = 0.0f;
  const float4 r0 = CloudF4(kO_prev_vp0);
  const float4 r1 = CloudF4(kO_prev_vp1);
  const float4 r2 = CloudF4(kO_prev_vp2);
  const float4 r3 = CloudF4(kO_prev_vp3);
  const float4 clip = float4(
      dot(r0, float4(world_yup, 1.0f)),
      dot(r1, float4(world_yup, 1.0f)),
      dot(r2, float4(world_yup, 1.0f)),
      dot(r3, float4(world_yup, 1.0f)));
  if (clip.w <= 1e-4f) return false;
  const float2 ndc = clip.xy / clip.w;
  prev_uv = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
  return all(prev_uv >= 0.0f) && all(prev_uv <= 1.0f);
}

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  const uint2 dim = g_push.dim_slots.xy;
  if (tid.x >= dim.x || tid.y >= dim.y) {
    return;
  }

  const Texture2D<float4> cur_tex   = g_textures[BindlessTexture2DIndex(g_push.dim_slots.z)];
  const Texture2D<float4> depth_tex = g_textures[BindlessTexture2DIndex(g_push.dim_slots.w)];
  const Texture2D<float4> prev_tex  = g_textures[BindlessTexture2DIndex(g_push.extra.x)];

  const float4 cur = cur_tex.Load(int3(tid.xy, 0));
  const bool reset = (g_push.extra.z & 1u) != 0u;
  if (reset) {
    g_out0[tid.xy] = cur;
    return;
  }

  // 3x3 neighborhood AABB clamp to eliminate ghosting on camera motion
  float4 mn = cur;
  float4 mx = cur;
  const int2 last = int2(dim) - 1;
  [unroll] for (int dy = -1; dy <= 1; ++dy) {
    [unroll] for (int dx = -1; dx <= 1; ++dx) {
      const int2 p = clamp(int2(tid.xy) + int2(dx, dy), int2(0, 0), last);
      const float4 s = cur_tex.Load(int3(p, 0));
      mn = min(mn, s);
      mx = max(mx, s);
    }
  }

  const float2 uv = (float2(tid.xy) + 0.5f) / float2(dim);
  const float3 ray_yup = CloudRayFromUV(uv);
  const float dist = max(depth_tex.Load(int3(tid.xy, 0)).x, 1500.0f);
  const float3 world_pt = CloudF4(kO_cam_pos).xyz + ray_yup * min(dist, 50000.0f);

  float2 prev_uv;
  if (!ReprojectPrevUV(world_pt, prev_uv)) {
    g_out0[tid.xy] = cur;
    return;
  }

  float4 hist = prev_tex.SampleLevel(g_samplers[kSamplerLinearClamp], prev_uv, 0.0f);
  hist = clamp(hist, mn, mx);

  // 85% history weight for smooth noise convergence without lag
  const float blend = 0.15f;
  g_out0[tid.xy] = lerp(hist, cur, blend);
}

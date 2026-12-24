// MCLA GPU renderer -- volumetric clouds, pass 2: temporal resolve (cs_6_0).
// Reprojects the marched cloud point into the previous frame's clip space (row-vector v * M)
// using 32-bit float cloud distance (RG32F) and blends with CloudPrevHist via RDR1's
// 3x3 mean/sigma variance clamp (0.93 history weight for smooth, noise-free clouds).

#include "clouds_common.hlsli"

bool ReprojectPrevUV(float3 world_yup, out float2 prev_uv) {
  prev_uv = 0.0f;
  const float4 r0 = CloudF4(kO_prev_vp0);
  const float4 r1 = CloudF4(kO_prev_vp1);
  const float4 r2 = CloudF4(kO_prev_vp2);
  const float4 r3 = CloudF4(kO_prev_vp3);
  // temporal::Camera::view_projection is row-vector (v' = v * M, see temporal_camera.h).
  const float4 clip = world_yup.x * r0 + world_yup.y * r1 + world_yup.z * r2 + r3;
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
  if (reset || cur.a < 0.0f) {
    g_out0[tid.xy] = cur;
    return;
  }

  // 3x3 mean/sigma variance clamp (matches rdr1_cloud_resolve.ps_6_0.hlsl)
  float4 m1 = 0.0f;
  float4 m2 = 0.0f;
  float count = 0.0f;
  const int2 last = int2(dim) - 1;
  [unroll] for (int dy = -1; dy <= 1; ++dy) {
    [unroll] for (int dx = -1; dx <= 1; ++dx) {
      const int2 p = clamp(int2(tid.xy) + int2(dx, dy), int2(0, 0), last);
      const float4 s = cur_tex.Load(int3(p, 0));
      if (s.a >= 0.0f) {  // a texel that was not marched holds nothing
        m1 += s;
        m2 += s * s;
        count += 1.0f;
      }
    }
  }
  const float4 mean = m1 / count;
  const float4 std_dev = sqrt(max(m2 / count - mean * mean, 0.0f));

  const float2 uv = (float2(tid.xy) + 0.5f) / float2(dim);
  const float3 ray_yup = CloudRayFromUV(uv);
  const float raw_dist = depth_tex.Load(int3(tid.xy, 0)).x;
  const float dist = (isfinite(raw_dist) && raw_dist > 1.0f) ? min(raw_dist, kCloudFar) : kCloudFar;
  // prev_vp row 3 already includes (cur_cam_pos, 1) * prev_vp in double precision (zero float32 cancellation).
  const float3 rel_pt = ray_yup * dist;

  float2 prev_uv;
  if (!ReprojectPrevUV(rel_pt, prev_uv)) {
    g_out0[tid.xy] = cur;
    return;
  }

  const float2 half_texel = 0.5f / float2(dim);
  const float2 sample_uv = clamp(prev_uv, half_texel, 1.0f - half_texel);
  // History that was not marched (scenery hid it) is no history: any of the four texels the sample would read.
  const int2 corner = int2(floor(sample_uv * float2(dim) - 0.5f));
  const float held = min(min(prev_tex.Load(int3(clamp(corner, int2(0, 0), last), 0)).a,
                             prev_tex.Load(int3(clamp(corner + int2(1, 0), int2(0, 0), last), 0)).a),
                         min(prev_tex.Load(int3(clamp(corner + int2(0, 1), int2(0, 0), last), 0)).a,
                             prev_tex.Load(int3(clamp(corner + int2(1, 1), int2(0, 0), last), 0)).a));
  if (held < 0.0f) {
    // Sky that scenery hid until now: one dithered march would show as grain until the history has built up,
    // so it starts from the march of the texels around it.
    g_out0[tid.xy] = mean;
    return;
  }
  float4 hist = prev_tex.SampleLevel(g_samplers[BindlessSamplerIndex(kSamplerLinearClamp)], sample_uv, 0.0f);
  if (!all(isfinite(hist))) {
    g_out0[tid.xy] = cur;
    return;
  }

  // Keep RDR1's smooth 0.90 convergence on steady cameras, and tighten variance + lower inertia
  // during high-speed camera shake/fast pans so clouds stay locked tightly to the shaking skyline.
  const float motion_px = length((sample_uv - uv) * float2(dim));
  const float fast_w = saturate((motion_px - 0.5f) * 0.12f);
  const float4 sigma = std_dev * lerp(1.5f, 1.0f, fast_w);
  hist = clamp(hist, mean - sigma, mean + sigma);

  const float history = lerp(0.90f, 0.55f, fast_w);
  float4 o = lerp(cur, hist, history);
  o.rgb = max(o.rgb, 0.0f);
  o.a = saturate(o.a);
  g_out0[tid.xy] = o;
}

// MCLA GPU renderer -- volumetric clouds, pass 1: primary raymarch (cs_6_0).
// Writes premultiplied HDR radiance + transmittance to g_out0 (RGBA16F) and
// mean cloud distance + opacity to g_out1 (RG16F).

#include "clouds_common.hlsli"

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  const uint2 dim = g_push.dim_slots.xy;
  if (tid.x >= dim.x || tid.y >= dim.y) {
    return;
  }

  const float2 uv = (float2(tid.xy) + 0.5f) / float2(dim);
  const float3 ray_yup = CloudRayFromUV(uv);
  const int steps = int(CloudF4(kO_detail_params).w + 0.5f);

  float cloud_dist = kCloudFar;
  // Store pre-exposure radiance in CloudCur/CloudHist so temporal history stays invariant to eye adaptation.
  const float4 res = MarchVolumetricClouds(ray_yup, float2(tid.xy), g_push.extra.w, steps, true, false, cloud_dist);

  g_out0[tid.xy] = res;
  g_out1[tid.xy] = float2(cloud_dist, 1.0f - res.a);
}

// MCLA GPU renderer -- volumetric clouds, pass 1: primary raymarch (cs_6_0).
// Writes premultiplied HDR radiance + transmittance to g_out0 (RGBA16F) and
// mean cloud distance + opacity to g_out1 (RG16F).

#include "clouds_common.hlsli"
#include "clouds_cover.hlsli"
#define CLOUD_MASK(q) g_textures[BindlessTexture2DIndex(g_push.dim_slots.z)].Load(int3(q, 0)).x
#include "clouds_keep.hlsli"

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  const uint2 dim = g_push.dim_slots.xy;
  if (tid.x >= dim.x || tid.y >= dim.y) {
    return;
  }

  // Nothing near this texel shows: it is left marked (alpha -1) so that the resolve takes no history from it.
  if (!CloudTexelKept(int2(tid.xy), int2(dim))) {
    g_out0[tid.xy] = float4(0.0f, 0.0f, 0.0f, -1.0f);
    g_out1[tid.xy] = float2(kCloudFar, 0.0f);
    return;
  }

  const float2 uv = (float2(tid.xy) + 0.5f) / float2(dim);
  const float3 ray_yup = CloudRayFromUV(uv);
  // Downward rays below every cloud layer cannot intersect any shell; skip weather/sky setup.
  if (ray_yup.y <= 0.0f && CloudF4(976u).z > 0.0f) {
    g_out0[tid.xy] = float4(0.0f, 0.0f, 0.0f, 1.0f);
    g_out1[tid.xy] = float2(kCloudFar, 0.0f);
    return;
  }
  const int steps = int(CloudF4(kO_detail_params).w + 0.5f);

  float cloud_dist = kCloudFar;
  // Store pre-exposure radiance in CloudCur/CloudHist so temporal history stays invariant to eye adaptation.
  const float4 res = MarchVolumetricClouds(ray_yup, float2(tid.xy), g_push.extra.w, steps, true, false, cloud_dist);

  g_out0[tid.xy] = res;
  g_out1[tid.xy] = float2(cloud_dist, 1.0f - res.a);
}

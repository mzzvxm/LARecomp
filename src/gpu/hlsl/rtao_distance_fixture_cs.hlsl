// Uses the world AO distance query on the known geometry of rt_as_parity_test.
// Compile with DXC -T cs_6_5 -E main and run larecomp_rt_as_parity_test d3d12
// with the resulting blob. Replacing a miss with zero in a scratch copy of
// the query must make the test fail.
RaytracingAccelerationStructure gCarRtTlas : register(t0);
RWByteAddressBuffer gHits : register(u1);

// The fixture's alpha texture has an opaque and a transparent half.
bool CityHitAlphaBlocks(float alpha, float reference) { return alpha >= reference; }
#include "rtao_alpha_rules.hlsli"
// The test mesh has a stable normal; the predicate itself is the live one.
float3 CarRtHitNormal(uint instance, uint primitive, float2 bary, float3x4 transform, float3 direction) {
  return float3(0, 0, -1);
}
#include "rtao_self_hit.hlsli"

bool RtAoDistanceAccept(uint candidate, uint geometry, uint primitive, float2 bary, float distance,
                        float footprint, float spread, uint salt) {
  const float alpha = bary.x < 0.5f ? 1.0f : 0.0f;
  return AcceptCandidate(3u, true, alpha, 0.5f, 0.0f);
}
bool RtAoDistanceSelfHit(uint instance, uint geometry, uint primitive, float2 bary, float3x4 transform,
                         float3 direction, uint own_instance, uint own_primitive, float3 normal) {
  return SelfHit(instance, primitive, bary, transform, direction, own_instance, own_primitive, normal);
}
#include "rtao_distance_query.hlsli"

static const float2 kOrigins[6] = {
    float2(0.25f, 0.25f), float2(1.25f, 0.25f), float2(4.25f, 0.25f),
    float2(5.25f, 0.25f), float2(4.25f, 0.25f), float2(0.25f, 0.25f)
};
static const uint kMasks[6] = {1u, 1u, 2u, 2u, 2u, 3u};

[numthreads(8, 1, 1)]
void main(uint3 thread : SV_DispatchThreadID) {
  const uint i = thread.x;
  if (i >= 6u) return;
  const float reach = 4.0f;
  const float limit = (i == 3u || i == 4u) ? 1.5f : reach;
  const uint city = i == 1u ? 1u : (i == 2u || i == 3u || i == 5u) ? 2u : 0u;
  float hit = RtAoDistanceRay(float3(kOrigins[i], -1.0f), float3(0, 0, 1), limit, reach,
                              kMasks[i], city, 0.0f, 0.0f, 0u, i == 0u || i == 4u || i == 5u,
                              i == 4u ? 1u : 0u, i == 4u ? 1u : 0u,
                              float3(0, 0, -1), 0.0f);
  // The runner expects one metre for ray 0: both self hits must be rejected.
  // Ray 2 has two accepted hits and must choose
  // the closer one. Ray 3 must find a two-metre city hit beyond the car limit;
  // ray 4 skips its near self-hit and misses the car past that limit. Ray 5
  // selects the nearer city hit over the farther accepted car hit.
  if (i == 0u) hit = hit == kRtAoDistanceMiss ? 1.0f : 0.0f;
  if (i == 3u) hit = hit == 2.0f ? kRtAoDistanceMiss : 0.0f;
  if (i == 5u) hit = hit == 1.0f ? kRtAoDistanceMiss : 0.0f;
  uint4 result = uint4(0xffffffffu, 0xffffffffu, 0xffffffffu, 0u);
  if (hit != kRtAoDistanceMiss) {
    const uint3 labels[3] = {uint3(17u, 1u, 0u), uint3(17u, 0u, 0u), uint3(29u, 1u, 1u)};
    result = uint4(labels[min(i, 2u)], asuint(hit));
  }
  gHits.Store4(i * 20u, result);
  gHits.Store(i * 20u + 16u, hit == kRtAoDistanceMiss ? 0u : 1u);
}

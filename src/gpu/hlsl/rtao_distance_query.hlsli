#ifndef MCLA_GPU_RTAO_DISTANCE_QUERY_HLSLI
#define MCLA_GPU_RTAO_DISTANCE_QUERY_HLSLI

// Negative values distinguish a missed ray from a receiver that was not traced.
static const float kRtAoDistanceMiss = -1.0f;
static const float kRtAoDistanceInvalid = -2.0f;

// Car BLAS geometry is opaque. Forcing its candidates non-opaque lets the
// query reject self faces before selecting the nearest hit, even when a
// different blocker is at the same distance. City cutouts use their normal
// opaque/non-opaque flags and the trace's alpha decision in a separate query.
float RtAoDistanceCar(float3 origin, float3 direction, float limit, uint mask, bool own,
                      uint instance, uint primitive, float3 normal) {
  if (limit <= 0.0f || mask == 0u) return kRtAoDistanceMiss;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.0f;
  ray.TMax = limit;
  RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> query;
  query.TraceRayInline(gCarRtTlas, RAY_FLAG_NONE, mask, ray);
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        (!own || !RtAoDistanceSelfHit(query.CandidateInstanceIndex(), query.CandidateGeometryIndex(),
                                       query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(),
                                       query.CandidateObjectToWorld3x4(), direction, instance, primitive, normal)))
      query.CommitNonOpaqueTriangleHit();
  }
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : kRtAoDistanceMiss;
}

float RtAoDistanceCity(float3 origin, float3 direction, float reach, uint mask,
                       float footprint, float spread, uint salt) {
  if (reach <= 0.0f || mask == 0u) return kRtAoDistanceMiss;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.0f;
  ray.TMax = reach;
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(gCarRtTlas, RAY_FLAG_NONE, mask, ray);
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        RtAoDistanceAccept(query.CandidateInstanceID(), query.CandidateGeometryIndex(),
                           query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(),
                           query.CandidateTriangleRayT(), footprint, spread, salt))
      query.CommitNonOpaqueTriangleHit();
  }
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : kRtAoDistanceMiss;
}

float RtAoDistanceRay(float3 origin, float3 direction, float limit, float reach, uint mask, uint city_mask,
                      float footprint, float spread, uint salt, bool own,
                      uint instance, uint primitive, float3 normal, float lift) {
  const float car = RtAoDistanceCar(origin, direction, limit, mask & ~city_mask, own, instance, primitive, normal);
  const float city = RtAoDistanceCity(origin, direction, reach, mask & city_mask, footprint, spread, salt);
  const float hit = car == kRtAoDistanceMiss ? city : city == kRtAoDistanceMiss ? car : min(car, city);
  // RayT starts at the lifted origin. Carry distance from the receiver.
  return hit == kRtAoDistanceMiss ? hit : length(normal * lift + direction * hit);
}

#endif

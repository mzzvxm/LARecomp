#ifndef MCLA_CAR_BODY_SHADOW_COMMON
#define MCLA_CAR_BODY_SHADOW_COMMON

#include "car_body_shadow_limits.hlsli"
// Retain some light reflected by the surrounding road. The fit to a traced
// low coupe leaves this fill even where the body covers most of the sky.
static const float kBodySkyStrength = 0.92f;
static const float kBodySkyFloor = 0.10f;
static const float kBodySkyWeight = 0.375f;
// A narrow gap under a close chassis can still admit direct light. Retain
// some of the lit weighting where the box approximates that gap.
static const float kBodyShadowedSkyWeight = 0.55f;
// Near-horizontal eye rays resolve very few samples through the gap at the sill.
static const float kBodySkyFacingStart = 0.055f;
static const float kBodySkyFacingFull = 0.08f;
// The box takes over the old under-vehicle heuristic where it blocks most of the sky.
static const float kBodyContactHandoff = 0.5f;

float BodyRectangleTerm(float x, float z, float h) {
  const float a = sqrt(x * x + h * h);
  const float b = sqrt(z * z + h * h);
  return (x / a) * atan(z / a) + (z / b) * atan(x / b);
}

float BodySkyVisibility(float3 local, float3 half_size) {
  const float h = max(-half_size.y - local.y, 0.01f);
  const float range = length(float3(max(abs(local.x) - half_size.x, 0.0f), h,
                                    max(abs(local.z) - half_size.z, 0.0f)));
  if (range >= kBodySkyReach) return 1.0f;
  const float x0 = -half_size.x - local.x, x1 = half_size.x - local.x;
  const float z0 = -half_size.z - local.z, z1 = half_size.z - local.z;
  // Cosine-weighted solid angle of the underside, divided by the whole hemisphere.
  const float occluded = (BodyRectangleTerm(x1, z1, h) - BodyRectangleTerm(x0, z1, h) -
                          BodyRectangleTerm(x1, z0, h) + BodyRectangleTerm(x0, z0, h)) * 0.1591549431f;
  return 1.0f - saturate(occluded) * (1.0f - smoothstep(kBodySkyFadeStart, kBodySkyReach, range));
}

float BodyCastEdge(float3 local, float3 half_size, float3 sun) {
  const float sx = -sun.x / max(sun.y, kBodyLocalSunStart);
  const float sz = -sun.z / max(sun.y, kBodyLocalSunStart);
  const float x = local.x + local.y * sx, z = local.z + local.y * sz;
  // Intersect the ray with the rectangle swept from the lower face to the upper face.
  const float sides = max(abs(x) - half_size.x - half_size.y * abs(sx),
                          abs(z) - half_size.z - half_size.y * abs(sz));
  const float span = sqrt(sx * sx + sz * sz);
  if (span <= 1e-5f) return sides;
  const float diagonal = (abs(sz * x - sx * z) - abs(sz) * half_size.x - abs(sx) * half_size.z) / span;
  return max(sides, diagonal);
}

float BodySlabEntry(float p, float half_width, float direction) {
  return ((direction >= 0.0f ? -p : p) - half_width) / max(abs(direction), 1e-5f);
}

float BodyCastDistanceFade(float3 local, float3 half_size, float3 sun) {
  // For a ray already inside the projected outline, the last slab it
  // reaches is where the ray enters the box.
  const float entry = max(BodySlabEntry(local.y, half_size.y, sun.y),
                          max(BodySlabEntry(local.x, half_size.x, sun.x),
                              BodySlabEntry(local.z, half_size.z, sun.z)));
  return 1.0f - smoothstep(kBodyCastFadeStart, kBodyCastReach, entry);
}

float BodySunStrength(float world_sun_up, float local_sun_up) {
  return smoothstep(kBodySunStart, kBodySunFull, world_sun_up) *
         smoothstep(kBodyLocalSunStart, kBodyLocalSunFull, local_sun_up);
}

float BodyVisibilityWithTrace(float box_visibility, float traced_sun) {
  // A mesh shadow already present in the traced car term is authoritative there.
  // Leave the box in the open parts of the trace and fade it through the penumbra.
  return lerp(1.0f, box_visibility, saturate(traced_sun));
}

float BodyLightFactor(float before, float body_sky, float sun_share,
                      float cascade, float raster_sun, float body_sun) {
  // The scene colour already includes the cascade. The box and contact use the smaller
  // direct visibility. Compare the whole result to the ordinary AO/contact apply:
  // reusing its AO on the box's remaining sky counts occlusion of the same body twice.
  const float sun = cascade > 1e-5f ? min(raster_sun, body_sun) / cascade : 1.0f;
  return min(before, lerp(body_sky, sun, sun_share));
}

#endif

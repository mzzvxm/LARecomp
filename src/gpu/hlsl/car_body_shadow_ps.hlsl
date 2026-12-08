#include "ao_common.hlsli"
#include "car_body_shadow_vertex.hlsli"
#include "car_body_shadow_common.hlsli"
#include "host_pass_samplers.hlsli"

// The feather scales with the pixel's footprint. Hold it between the small seam
// seen beside a close tyre and a fraction of a sill at distant, coarse pixels.
static const float kFeatherPixelShare = 0.65f;
static const float kFeatherMin = 0.035f;
static const float kFeatherMax = 0.18f;
static const float kGrazingFeather = 0.20f;
static const float kGroundedShoulderFeather = 0.12f;
// The cosine limit keeps sloped roads while rejecting walls even when the material is unknown.
static const float kReceiverSlopeCosine = 0.45f;
// The extra feather is for a grounded chassis's shoulder. Remove it between
// the first two lift steps and spread the transition over 20 cm at the sill.
static const float kShoulderLiftStart = 0.25f;
static const float kShoulderLiftEnd = 0.50f;
static const float kSillTransition = 0.10f;
// Ignore contact-sized discrepancies in depth, but never shade across a sample
// that belongs to a different surface in a pixel shared by road and a silhouette.
static const float kSampleDepthTolerance = 0.025f;

bool BodyReceiverClass(float2 material) {
  const uint surface = GbRt3Class(material);
  // Solid ground can be unclassified or use the road, pavement, terrain or world shader.
  // Depth, underside height and slope still decide whether it lies under the body.
  return (GbRt3Flags(material) & GB_FLAG_VEHICLE) == 0u &&
         (surface <= GB_CLASS_LOD || surface == GB_CLASS_GARAGE_FLOOR);
}

float2 main(BodyVertex input) : SV_Target {
  const int2 pixel = int2(input.position.xy);
  const float t = AoLinearDepth(AoLoadStored(pixel));
#if AO_DEPTH_MS
  // Allow the depth change across the pixel on a grazing road. The samples are
  // less than a pixel apart in each axis. The stencil test still rejects a
  // mixed road and vehicle pixel even where the depths are close.
  const float sample_depth_tolerance = kSampleDepthTolerance + 0.75f * (abs(ddx(t)) + abs(ddy(t)));
#endif
  const float3 receiver = AoViewPos(input.position.xy, g_push.sizes.xy, t);
  const float3 axes_r = input.right.xyz, axes_u = input.up.xyz, axes_b = input.back.xyz;
  const float3 delta = receiver - input.center;
  const float3 local = float3(dot(delta, axes_r), dot(delta, axes_u), dot(delta, axes_b));
  const float3 half_size = float3(input.right.w, input.up.w, input.back.w);
  const float3 normal = cross(ddx(receiver), ddy(receiver));
  const float facing = abs(dot(normal, axes_u)) * rsqrt(max(dot(normal, normal), 1e-18f));
  if (t >= kAoSky || local.y > -half_size.y + kBodyReceiverAboveFloor ||
      local.y < -half_size.y - kBodyReceiverDrop || facing < kReceiverSlopeCosine) discard;
#if AO_DEPTH_MS
  uint width, height, samples;
  g_textures_ms[BindlessTextureMSIndex(g_push.slots.x)].GetDimensions(width, height, samples);
  for (uint s = 0; s < samples; ++s) {
    if (g_push.slots2.x != 0xFFFFFFFFu && !BodyReceiverClass(g_textures_ms[BindlessTextureMSIndex(g_push.slots2.x)].Load(pixel, s).xy)) discard;
    if (s != g_push.slots.y && abs(AoLinearDepth(g_textures_ms[BindlessTextureMSIndex(g_push.slots.x)].Load(pixel, s).r) - t) > sample_depth_tolerance) discard;
    if (g_push.slots.z != 0xFFFFFFFFu) {
      const uint vehicle = StencilOf(g_utextures_ms[BindlessUintTextureMSIndex(g_push.slots.z)].Load(pixel, s)) >> 2u;
      if (vehicle > 0u && vehicle < 24u) discard;
    }
  }
#else
  if (g_push.slots2.x != 0xFFFFFFFFu && !BodyReceiverClass(g_textures[BindlessTexture2DIndex(g_push.slots2.x)].Load(int3(pixel, 0)).xy)) discard;
  if (g_push.slots.z != 0xFFFFFFFFu) {
    const uint stencil = StencilOf(g_utextures[BindlessUintTexture2DIndex(g_push.slots.z)].Load(int3(pixel, 0)));
    const uint vehicle = stencil >> 2u;
    if (vehicle > 0u && vehicle < 24u) discard;
  }
#endif
  const float3 to_sun = g_push.light.xyz;
  const float3 sun = float3(dot(to_sun, axes_r), dot(to_sun, axes_u), dot(to_sun, axes_b));
  float direct = 1.0f;
  const float strength = BodySunStrength(g_push.light.w, sun.y);
  if (strength > 0.0f) {
    // At a grazing angle use the lower chassis so it cannot create a long cast from the roof line.
    const float high_sun = smoothstep(kBodyTrimSunStart, kBodyTrimSunEnd, g_push.light.w);
    const float trimmed = half_size.y * kBodyGrazingTrim * (1.0f - high_sun);
    const float inset = kBodyGrazingInset * (1.0f - high_sun);
    const float3 cast_half = half_size - float3(inset, trimmed, 0.5f * inset);
    const float3 cast_local = local + float3(0.0f, trimmed, 0.0f);
    const float edge = BodyCastEdge(cast_local, cast_half, sun);
    // A narrow soft edge stays on the inside of the chassis cast.
    const float footprint = 2.0f * g_push.lens.y * t / g_push.sizes.y;
    const float outside = max(abs(local.x) - half_size.x, abs(local.z) - half_size.z);
    const float grounded = 1.0f - smoothstep(kShoulderLiftStart, kShoulderLiftEnd, -half_size.y - local.y);
    const float shoulder = kGroundedShoulderFeather * grounded * smoothstep(-kSillTransition, kSillTransition, outside);
    const float feather = clamp(footprint * kFeatherPixelShare, kFeatherMin, kFeatherMax) + kGrazingFeather * (1.0f - high_sun) + shoulder;
    if (edge < 0.0f) {
      const float weight = strength * BodyCastDistanceFade(cast_local, cast_half, sun);
      direct = lerp(1.0f, smoothstep(-feather, 0.0f, edge), weight);
    }
  }
  float sky = BodySkyVisibility(local, half_size);
  if (g_push.slots2.y != 0xFFFFFFFFu && min(sky, direct) < 1.0f) {
    const float2 uv = input.position.xy / g_push.sizes.xy;
    const float mesh_sun = g_textures[BindlessTexture2DIndex(g_push.slots2.y)].SampleLevel(g_samplers[kSamplerLinearClamp], uv, 0.0f).y;
    direct = BodyVisibilityWithTrace(direct, mesh_sun);
    // Prefer the mesh sky result where both the sky pass and a car ray hit cover
    // the pixel. A short or disabled sky trace still needs the body's own term.
    if (length(receiver) <= g_push.extra.x) sky = BodyVisibilityWithTrace(sky, mesh_sun);
  }
  if (min(sky, direct) >= 1.0f) discard;
  return float2(sky, direct);
}

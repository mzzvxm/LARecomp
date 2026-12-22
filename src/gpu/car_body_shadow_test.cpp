#include "car_body_shadow_rules.h"
#include "hlsl_cpp_shim.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace hlsl_shim {
using std::atan;
using mcla::gpu::car_body_shadow::kBodyCastFadeStart;
using mcla::gpu::car_body_shadow::kBodyCastReach;
using mcla::gpu::car_body_shadow::kBodyLocalSunStart;
using mcla::gpu::car_body_shadow::kBodyLocalSunFull;
using mcla::gpu::car_body_shadow::kBodySkyFadeStart;
using mcla::gpu::car_body_shadow::kBodySkyReach;
using mcla::gpu::car_body_shadow::kBodySunFull;
using mcla::gpu::car_body_shadow::kBodySunStart;
#include "hlsl/car_body_shadow_common.hlsli"
}

namespace body = mcla::gpu::car_body_shadow;

void Check(bool ok, const char* what) {
  if (ok) return;
  std::fprintf(stderr, "%s\n", what);
  std::exit(1);
}

int main() {
  using namespace hlsl_shim;
  Check(!body::SelectSettings(true, true, false, false, false).Active(),
        "both rows on keep the guest decal without a trace");
  const auto player = body::SelectSettings(true, false, true, false, false);
  const auto other = body::SelectSettings(false, true, true, false, false);
  Check(player.player && !player.other && !other.player && other.other,
        "each row owns only its class when tracing is available");
  Check(!body::SelectSettings(false, false, true, false, false).Active() &&
        !body::SelectSettings(true, true, true, false, true).Active(),
        "disabled rows and the game-decal override keep the guest decal");
  const auto skipped = body::SelectSettings(true, true, false, true, true);
  Check(skipped.skip && !skipped.Active(), "the debug skip still overrides both kinds of shadow");

  const body::TraceBounds caster{{-2, -1, 3}, {2, 1, 7}, true};
  const body::TraceBounds subject{{-1, -0.5f, 4}, {1, 0.5f, 6}, true};
  const body::TraceBounds neighbour{{2, -0.5f, 4}, {4, 0.5f, 6}, true};
  const body::TraceBounds traces[] = {caster, neighbour};
  Check(body::MatchTraceBounds(subject, traces) == 0 &&
        body::MatchTraceBounds(subject, {}) == body::kNoTraceMatch,
        "only a body inside the recorded trace can use the replacement");
  const body::TraceBounds ambiguous[] = {caster, caster};
  Check(body::MatchTraceBounds(subject, ambiguous) == body::kNoTraceMatch,
        "an ambiguous traced caster keeps the game decal");
  const body::TraceBounds partly_traced{{-1, -0.5f, 4}, {3, 0.5f, 6}, true};
  Check(body::MatchTraceBounds(partly_traced, traces) == body::kNoTraceMatch,
        "partial overlap does not assign another car's traced shadow");

  // Sweep past the GT-R. The projected lower body crosses the mesh's
  // lateral edge even though the same complete car stays in the trace.
  const body::TraceBounds gtr{{0, 0, 0}, {2.209f, 0.933f, 4.468f}, true};
  for (float clearance : {0.00961f, -0.00239f, -0.01146f, 0.00011f}) {
    const body::TraceBounds mesh{{-clearance, -0.14f, -0.12f}, {2.25f, 1.1f, 4.6f}, true};
    const body::TraceBounds pair[] = {caster, mesh};
    Check(body::MatchTraceBounds(gtr, pair) == 1, "camera yaw keeps the GT-R body matched");
  }
  const body::TraceBounds clipped[] = {{{0.03f, 0, 0}, gtr.high, true}};
  Check(body::MatchTraceBounds(gtr, clipped) == body::kNoTraceMatch,
        "a larger mismatch keeps the original decal");
  const body::TraceBounds close[] = {{{0.014f, 0, 0}, gtr.high, true}, gtr};
  Check(body::MatchTraceBounds(gtr, close) == body::kNoTraceMatch,
        "two plausible meshes cannot claim the same body");
  const body::TraceBounds opposite[] = {{gtr.low, {2.195f, 0.933f, 4.468f}, true}};
  Check(body::MatchTraceBounds(gtr, opposite) == 0, "the opposite edge has the same allowance");

  const float3 half = {0.9f, 0.3f, 2.0f};
  const float3 sun = {0.5f, 0.8660254f, 0.0f};
  const float move = sun.x / sun.y;
  const float edge_at_rest = BodyCastEdge({0.97f, -0.45f, 0.0f}, half, sun);
  const float edge_lifted = BodyCastEdge({0.97f - move, -1.45f, 0.0f}, half, sun);
  Check(std::abs(edge_at_rest - edge_lifted) < 1e-6f, "a metre of clearance moves the cast by cotangent of elevation");
  Check(BodyCastEdge({0.0f, -0.45f, 0.0f}, half, sun) < 0.0f, "sun is blocked directly below a low body");
  Check(BodyCastEdge({0.0f, -2.45f, 0.0f}, half, sun) > 0.0f, "the lifted shadow leaves the center");
  Check(BodyCastEdge({0.85f, -0.45f, 1.95f}, half, {0.5f, 0.7071068f, 0.5f}) > 0.0f, "the diagonal cast excludes a swept corner");
  const float3 low_sun = {0.0f, 0.0871557f, 0.9961947f};
  const float3 ground = {0.0f, -0.5f, -1.0f};
  const float entry = (0.5f - half.y) / low_sun.y;
  const float mid_fade = (kBodyCastFadeStart + kBodyCastReach) * 0.5f;
  Check(BodyCastEdge(ground, half, low_sun) < 0.0f && BodyCastDistanceFade(ground, half, low_sun) == 1.0f,
        "a grounded chassis keeps its cast at five degrees");
  Check(std::abs(BodyCastDistanceFade(ground - low_sun * (mid_fade - entry), half, low_sun) - 0.5f) < 1e-5f,
        "the grazing cast fades along the ray");
  Check(BodyCastDistanceFade(ground - low_sun * (kBodyCastReach + 0.1f - entry), half, low_sun) == 0.0f,
        "the cast is gone at the projection limit");
  Check(BodySlabEntry(3.0f, 1.0f, -0.5f) == 4.0f && BodySlabEntry(-3.0f, 1.0f, 0.5f) == 4.0f,
        "the leading face changes with the ray direction");
  const float center = BodySkyVisibility({0.0f, -0.45f, 0.0f}, half);
  const float edge = BodySkyVisibility({0.85f, -0.45f, 0.0f}, half);
  Check(0.0f < center && center < edge && edge < 1.0f, "more sky is visible at the edge");
  Check(BodySkyVisibility({0.0f, -2.45f, 0.0f}, half) == 1.0f, "the raised body no longer blocks the nearby sky");
  Check(BodySunStrength(kBodySunStart, 1.0f) == 0.0f && BodySunStrength(kBodySunFull, 1.0f) == 1.0f,
        "sun fades in above the horizon");
  Check(BodySunStrength(1.0f, kBodyLocalSunStart + 0.001f) < 0.01f, "sun fades at a tilted box's lower limit");
  Check(BodyVisibilityWithTrace(0.25f, 0.0f) == 1.0f && BodyVisibilityWithTrace(0.25f, 1.0f) == 0.25f &&
        BodyVisibilityWithTrace(0.25f, 0.5f) == 0.625f, "the proxy recedes continuously where the mesh ray already casts");
  Check(BodyLightFactor(0.75f, 1.0f, 0.5f, 1.0f, 1.0f, 0.9f) == 0.75f,
        "a sun feather cannot brighten road already darkened by AO");
  Check(BodyLightFactor(0.65f, 1.0f, 0.5f, 1.0f, 0.8f, 1.0f) == 0.65f,
        "neutral box visibility preserves the old AO and contact result");
  Check(std::abs(BodyLightFactor(0.65f, 1.0f, 0.5f, 1.0f, 0.3f, 0.3f) - 0.65f) < 1e-6f,
        "matching direct shadows combine once");
  Check(BodyLightFactor(0.75f, 0.8f, 0.5f, 1.0f, 1.0f, 0.0f) == 0.4f,
        "screen AO is not repeated on the sky remaining in the box's sun shadow");
  Check(BodyLightFactor(1.0f, 0.4f, 0.0f, 1.0f, 1.0f, 1.0f) == 0.4f,
        "sky occlusion alone applies with no sun or general AO");

  using body::DecalHandoff;
  const body::DecalCoverage frame[] = {{10, true, true}, {20, false}, {30, true},
                                      {40, true, true}, {40, false}};
  Check(body::Handoff(frame, 10, true) == DecalHandoff::kApplied, "only the submitted object replaces its decal");
  Check(body::Handoff(frame, 20, true) == DecalHandoff::kStock, "a car with its setting off keeps its decal");
  Check(body::Handoff(frame, 30, true) == DecalHandoff::kNotSubmitted, "a culled box keeps its decal after another box draws");
  Check(body::Handoff(frame, 10, false) == DecalHandoff::kNotSubmitted, "a failed apply keeps the decal");
  Check(body::Handoff(frame, 40, true) == DecalHandoff::kAmbiguous, "an ambiguous key cannot suppress either object");
  Check(body::Handoff(frame, 0, true) == DecalHandoff::kNoKey && body::Handoff(frame, 11, true) == DecalHandoff::kNoBody,
        "missing and unknown keys cannot match a neighbour");
  Check(body::Handoff({}, 10, true) == DecalHandoff::kNoBody, "a new frame cannot use a stale submission");
  std::puts("car body shadow geometry, lighting and decal handoff passed");
}

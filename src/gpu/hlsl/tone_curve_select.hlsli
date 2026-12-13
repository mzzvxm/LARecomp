// One selector for the non-game tone curves. The caller supplies an exposure
// calibrated for GT7 or AgX and the game's output at neutral 0.18 as grey.
// Values match hdr_tonemap_rules.h ToneCurve. The game path uses its original
// shader and does not call this function.
#ifndef MCLA_TONE_CURVE_SELECT_HLSLI
#define MCLA_TONE_CURVE_SELECT_HLSLI

#include "tone_curve_gt7.hlsli"
#include "tone_curve_aces.hlsli"
#include "tone_curve_agx.hlsli"

float3 SelectToneCurve(float3 color, uint choice, float grey, float peak,
                       float paper_white, float exposure) {
  if (choice == 1) return ToneGt7(color, exposure, peak, paper_white);
  if (choice == 2) return ToneAces(color, grey, peak);
  if (choice == 3) return ToneAgx(color, exposure, peak);
  return color;
}

// The last constant is ACES grey or the GT7/AgX exposure, calibrated together
// with the other constants. A pending switch keeps the entire old block.
float3 SelectToneCurveForDraw(float3 color, float4 constants) {
  float grey = constants.x == 2.0f ? constants.w : 0.0f;
  return SelectToneCurve(color, uint(constants.x), grey, constants.y, constants.z, constants.w);
}
#endif

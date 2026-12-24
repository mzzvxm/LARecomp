#pragma once
// ===========================================================================
// LARecomp shader pack builder -- variants "car_paint" and "car_rain_vs"
// ===========================================================================
// Two cooperating stages for MCLA's vehicle paint shaders:
//   1. kFeatureCarPaint (feature 20, pixel stage, 64 bytes of constants):
//      Patches xCarPaintCustomizable::PS_CarPaint (0x439B193A3F675533) and
//      xAmbientCarPaint::PSAmbientCarPaint (0x9A6BE351ED46662D) with:
//        - Paint-aware GTR/GGX sun & moon direct specular that reads MCLA's own
//          material registers (DL0.y/w, DL1.y/z, DL4.y, noiseColoredSampler,
//          VinylSampler alpha) to distinguish matte, gloss, metallic, pearlescent,
//          and sparkle finishes, masked by MCLA's sun shadow collector and baked AO.
//        - Procedural object-space triplanar raindrops (static beads + running
//          drops with trails & bead absorption + Mikkelsen 2020 surface-gradient
//          normal perturbation) synced to MCLA's live weather and game clock.
//      Composes cleanly with kFeatureCarSelfRefl (feature 5) and kFeatureGBuffer
//      (feature 10), forwarding raindrop-perturbed normals into G-buffer RT1 so
//      deferred street-lamp/headlight/neon GGX and SSR catch the droplets too.
//   2. kFeatureCarRainVs (feature 21, vertex stage, 0 constants, spec twin):
//      Patches xCarPaintCustomizable__VS_CarPaint and
//      xAmbientCarPaint__VSAmbientCarPaint to export car-body object-space
//      position (TEXCOORD13) and normal (TEXCOORD14) right after gCarMtxBuffer
//      skinning so raindrops flow consistently down doors/bumpers (-Y) and along
//      roof/hood/trunk (+/-Z) regardless of vehicle world orientation.
//      Composes cleanly with kFeatureGBufferVs (which uses TEXCOORD15).

#include <cstdint>
#include <string_view>

#include "shaderpack/variant_pack.h"

namespace larecomp::shaderpack {

inline constexpr uint32_t kCarPaintVersion = 1;
inline constexpr uint32_t kCarRainVsVersion = 1;

// Transform one pixel shader HLSL text for kFeatureCarPaint.
VariantTransformResult TransformCarPaintHlsl(const VariantShader& shader, std::string_view hlsl, const StageContext& ctx);

// Transform one vertex shader HLSL text for kFeatureCarRainVs.
VariantTransformResult TransformCarRainVsHlsl(const VariantShader& shader, std::string_view hlsl, const StageContext& ctx);

VariantDef MakeCarPaintVariant();
VariantDef MakeCarRainVsVariant();

}  // namespace larecomp::shaderpack

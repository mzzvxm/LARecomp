#pragma once
// ===========================================================================
// LARecomp shader pack builder -- variant "car_paint" (feature 20)
// ===========================================================================
// Pixel-only stage (112 bytes of constants, zero vertex shader edits needed)
// for MCLA's vehicle paint and window shaders:
//   - xCarPaintCustomizable::PS_CarPaint       (0x439B193A3F675533)
//   - xAmbientCarPaint::PSAmbientCarPaint      (0x9A6BE351ED46662D)
//   - xCarGlass::PS_GlassFront                 (0x4594B239C3B63D42)
//   - xAmbientCarGlass::PSAmbientGlassFront    (0x6C1A3BE6B0509155)
//   - xBlackOpaqueGlass::PS_GlassFront         (0x67F040F3F685FD68)
//
// Because LARecomp controls the host CPU draw path, Scene::FillVariantBlock
// inverts the car's live gWorld matrix (VS c0..c3) per draw and passes the
// 3x4 world-to-object inverse (g_CarPaintInvM0..2) directly in the constants.
// Every car body panel and every windshield/window therefore gets exact
// car-body object-space raindrop flow without touching any vertex shader.
//
// Features:
//   1. Paint-aware GTR/GGX sun & moon specular reading MCLA's DL0/DL1/DL4,
//      noiseColoredSampler, and VinylSampler alpha to distinguish matte, gloss,
//      metallic, pearlescent, sparkle, and vinyl finishes, masked by MCLA's
//      sun shadow collector and baked AO.
//   2. Procedural object-space triplanar raindrops (static beads + running
//      streaks with bead absorption + Mikkelsen 2020 surface-gradient normal
//      perturbation + overcast bead rim shading) on both vehicle paint and
//      glass, synced to MCLA's live weather and game clock.
//   3. Composes cleanly with kFeatureCarSelfRefl (feature 5) and
//      kFeatureGBuffer (feature 10), forwarding raindrop-perturbed normals into
//      G-buffer RT1 so deferred street lamps, headlights, neon, and SSR catch
//      the droplets too.

#include <cstdint>
#include <string_view>

#include "shaderpack/variant_pack.h"

namespace larecomp::shaderpack {

inline constexpr uint32_t kCarPaintVersion = 10;

inline constexpr VariantShader kCarGlass = {"xCarGlass__PS_GlassFront", 0x4594B239C3B63D42ull};
inline constexpr VariantShader kInteriorGlass = {"xCarGlass__PS_InteriorGlass", 0xFD705246ABE541BCull};
inline constexpr VariantShader kTrafficGlass = {"xAmbientCarGlass__PSAmbientGlassFront", 0x6C1A3BE6B0509155ull};
inline constexpr VariantShader kOpaqueGlass = {"xBlackOpaqueGlass__PS_GlassFront", 0x67F040F3F685FD68ull};

// Transform one vehicle paint or glass pixel shader HLSL text for kFeatureCarPaint.
VariantTransformResult TransformCarPaintHlsl(const VariantShader& shader, std::string_view hlsl, const StageContext& ctx);

VariantDef MakeCarPaintVariant();

}  // namespace larecomp::shaderpack

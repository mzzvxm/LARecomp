#pragma once
// ===========================================================================
// LARecomp shader pack builder -- variant "pom" (feature 21)
// ===========================================================================
// Pixel-only Parallax Occlusion Mapping (POM) stage (160 bytes of constants,
// zero vertex shader edits) for MCLA's day & night city ground surfaces:
//   Roads (day + night):
//     - xCityRoad__PSCityRoad / xCityRoad__PSMultiLight
//     - xCityTunnelRoad__PSCityTunnelRoad / xCityTunnelRoad__PSMultiLight
//     - xCityRiverRoad__PSCityRiverRoad / xCityRiverRoad__PSMultiLight
//   Ground / Sidewalks / Pavements / Terrain / Grass (day + night):
//     - xCitySidewalk__PSCitySidewalk / xCitySidewalk__PSMultiLight
//     - xCityGroundGrime__PSCityGroundGrime / xCityGroundGrime__PSMultiLight
//     - xCityGroundDecalGrime__PSCityGroundDecalGrime / xCityGroundDecalGrime__PSMultiLight
//     - xCityGroundGrimeDecal__PSCityGroundGrimeDecal / xCityGroundGrimeDecal__PSMultiLight
//     - xCityTerrain__PSCityTerrain / xCityTerrain__PSMultiLight
//     - xCityGrass__PSCityGrass / xCityGrass__PSMultiLight
//
// Features:
//   - Camera-relative NDC->world reconstruction from SV_Position (full float32
//     precision anywhere in Los Angeles, works on day & night shaders alike).
//   - Schueler cotangent frame with D3D/Vulkan detSign correction.
//   - 6 live A/B height sources (DiffLum, InvDiffLum, HighPass, InvHighPass,
//     Specular/HeightSpecular, and Hybrid Asphalt + Raised Black Tarmac Repairs).
//   - 3-layer splat-weighted POM on xCityTerrain (displaces all 6 maps).
//   - Wet road puddle flattening via PuddleSampler.
//   - 6-step directional self-shadowing against MCLA's live sun (day) and moon
//     (night) + micro-cavity shading + G-buffer normal perturbation so street
//     lamps, car headlights, and SSR react to the 3D relief at night.
//   - 6 live debug views including Split-Screen A/B (left=POM ON, right=OFF).

#include <cstdint>
#include <string_view>

#include "shaderpack/variant_pack.h"

namespace larecomp::shaderpack {

inline constexpr uint32_t kPomVersion = 5;

bool IsPomShader(std::string_view name);

VariantTransformResult TransformPomHlsl(const VariantShader& shader, std::string_view hlsl,
                                        const StageContext& ctx = SoloContext(kFeaturePom));

VariantDef MakePomVariant();

}  // namespace larecomp::shaderpack

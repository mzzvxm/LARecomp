#pragma once

#include <cstdint>
#include <string_view>

#include "shaderpack/variant_pack.h"

namespace larecomp::shaderpack {

// The far city's mirror image on the water is drawn by the "Reflect" vertex shaders, which flip each vertex about a height it
// carries in its colour: red in whole metres, green the fraction, 29 m below sea level as zero. Some vertices of the city files
// have 255 in red, which is no height: the flip then puts them about 226 m up, and every triangle with such a corner is drawn as
// a tall dark block in the water. No road or hill comes near that height (the highest real value in the city files is below
// 180 m), so red 255 is read as "no height": the variant gives such a vertex no position, and its triangles are not drawn.
inline constexpr uint32_t kReflectMarkerVariantVersion = 1;

// Halfway between the red channel's two highest levels, on the 0..255 scale.
inline constexpr float kReflectMarkerRedAbove = 254.5f;

// The rule, on the vertex colour as the city files hold it (0xAARRGGBB).
constexpr bool HasNoReflectHeight(uint32_t colour) { return float((colour >> 16) & 0xFFu) > kReflectMarkerRedAbove; }

inline constexpr VariantShader kReflectMarkerShaders[] = {
    {"xCityLOD__VSCityLODReflect", 0xEF67100B72B1D01Cull},
    {"xCityLOD__VSCityLODReflectNight", 0x9F36334F6A3A7486ull},
    {"xCityDefaultLOD__VSCityDefaultLODReflect", 0x281165DDD802FA1Dull},
    {"xCityWindowLOD__VSCityLODReflect", 0x49FF7A41962782F5ull},
    {"xCityGroundLOD__VSCityGroundLODReflect", 0xC2C8FF1C8A5FC696ull},
};

VariantDef MakeReflectMarkerVariant();
VariantTransformResult TransformReflectMarkerHlsl(const VariantShader& shader, std::string_view hlsl);

}  // namespace larecomp::shaderpack

// LARecomp shader pack builder -- variant "reflect_marker": no dark blocks in the water from city vertices that have no reflection
// height (see reflect_marker.h).

#include "shaderpack/variants/reflect_marker.h"

#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "shaderpack/pack_format.h"
#include "shaderpack/variants/text_edit.h"

namespace larecomp::shaderpack {

using namespace textedit;

namespace {

constexpr std::string_view kColourInput = "in float4 iColor0 : COLOR0,";
// The weights 255 and 32 of the height in the colour: the shader has the rule this variant is for.
constexpr std::string_view kHeightWeights = "asfloat(uint4(0x437F0000, 0x42000000,";
// The last statement of main that writes the position, with its indent: the shared header quotes the line in a comment.
constexpr std::string_view kLastPosition = "\toPos.xyz = oPos.xyz * g_PosScale.xyz + g_PosOffset.xyz * oPos.w;";

}  // namespace

VariantTransformResult TransformReflectMarkerHlsl(const VariantShader& shader, std::string_view hlsl) {
  VariantTransformResult result;
  std::string text = NormalizeNewlines(hlsl);
  const auto fail = [&](std::string why) {
    result.error = std::string(shader.name) + ": " + std::move(why);
    return result;
  };

  if (CountOccurrences(text, kColourInput) != 1 || CountOccurrences(text, kHeightWeights) != 1) {
    return fail("not a reflection vertex shader with the height in its colour");
  }
  // A quiet NaN as the position: the rasterizer draws no triangle that has such a corner.
  const std::string edit = std::format(
      "{}\n\tif (iColor0.x * 255.0 > {:.1f})\n\t\toPos = asfloat(uint4(0x7FC00000, 0x7FC00000, 0x7FC00000, 0x7FC00000));",
      kLastPosition, kReflectMarkerRedAbove);
  std::string error;
  if (!ReplaceAllExactly(text, kLastPosition, edit, 1, "the position's last write", &error)) {
    return fail(std::move(error));
  }

  result.ok = true;
  result.hlsl = std::move(text);
  return result;
}

VariantDef MakeReflectMarkerVariant() {
  VariantDef def;
  def.feature = kFeatureReflectMarker;
  def.name = "reflect_marker";
  def.version = kReflectMarkerVariantVersion;
  def.needs_rpf = true;  // the city's shaders live in the RPF
  def.vertex = true;
  def.pixel_shaders.assign(std::begin(kReflectMarkerShaders), std::end(kReflectMarkerShaders));
  def.transform = [](const VariantShader& shader, std::string_view hlsl, const StageContext&) {
    return TransformReflectMarkerHlsl(shader, hlsl);
  };
  return def;
}

}  // namespace larecomp::shaderpack

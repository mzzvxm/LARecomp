#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "shaderpack/variants/stage_constants.h"
#include "shaderpack/variants/text_edit.h"

namespace larecomp::shaderpack {

// Insert the shared curve source and its constants. This is only the common
// preamble: each supported tone-map shader still needs its own curve edit.
inline VariantTransformResult InsertToneCurvePreamble(std::string_view hlsl, std::string_view source,
                                                       const StageContext& ctx) {
  using namespace textedit;
  VariantTransformResult result;
  std::string text = NormalizeNewlines(hlsl);
  std::string curves = NormalizeNewlines(source);
  const auto fail = [&](std::string error) {
    result.error = std::move(error);
    return result;
  };
  if (curves.empty() || CountOccurrences(curves, "float3 SelectToneCurve(") != 1 ||
      CountOccurrences(text, "g_ToneCurve") != 0) {
    return fail("tone curve source is missing, ambiguous, or already inserted");
  }
  std::string error;
  static constexpr ConstantMember kMembers[] = {{"float4", "g_ToneCurve"}};
  if (!DeclareConstants(text, ctx, "Tone curve constants: choice, peak, paper white, calibration.", kMembers, &error)) {
    return fail(std::move(error));
  }
  static constexpr Piece kMain[] = {Lit("#ifndef __spirv__"), Ws(0), Lit("[shader(\"pixel\")]"), Ws(0),
                                     Lit("#endif"), Ws(0), Lit("void main(")};
  if (!ReplaceOnce(text, kMain, 0, 6, "pixel shader main",
                   [&](std::string_view group) { return curves + "\n" + std::string(group); }, &error)) {
    return fail(std::move(error));
  }
  result.ok = true;
  result.hlsl = std::move(text);
  return result;
}

}  // namespace larecomp::shaderpack

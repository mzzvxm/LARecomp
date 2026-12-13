#pragma once

#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "shaderpack/variants/tone_curve_normal.h"

namespace larecomp::shaderpack {

// A capture-only variant. The ordinary shader is never edited to return these
// values. Mode 1 writes adapted input; mode 2 writes the immediate curve result.
// The transform fails closed if the existing curve or output anchors differ.
inline VariantTransformResult TransformToneCapture(std::string_view hlsl, const StageContext& ctx,
                                                    bool normal, ToneCurveView view) {
  using namespace textedit;
  VariantTransformResult result;
  const auto fail = [&](std::string why) { result.ok = false; result.error = std::move(why); return result; };
  const bool composed = (ctx.features & chain::FeatureBit(kFeatureToneCurve)) != 0;
  if (CountOccurrences(hlsl, "g_ToneCapture") != 0) return fail("tone capture is already inserted");
  std::string text;
  std::string error;
  if (composed) {
    text = NormalizeNewlines(hlsl);
    static constexpr ConstantMember members[] = {{"float4", "g_ToneCapture"}};
    if (!DeclareConstants(text, ctx, "Tone capture mode.", members, &error)) return fail(error);
  } else {
    // Reuse the validated input and output anchors, but retain the game's
    // original curve in this debug shader instead of selecting a new curve.
    constexpr std::string_view source = "float3 SelectToneCurve(float3 c) { return c; }\n";
    auto anchored = normal ? TransformNormalToneCurve(hlsl, source, ctx)
                           : TransformViewToneCurve(hlsl, source, ctx, view);
    if (!anchored.ok) return anchored;
    text = std::move(anchored.hlsl);
  }
  const std::string assignment = normal
      ? "r0.xyz = SelectToneCurveForDraw(larecomp_tone_input, g_ToneCurve);"
      : "r0.yzw = SelectToneCurveForDraw(larecomp_tone_input, g_ToneCurve);";
  const std::string capture = normal ? "float3 larecomp_curve_output = r0.xyz;"
                                     : "float3 larecomp_curve_output = r0.yzw;";
  if (!ReplaceAllExactly(text, assignment, composed ? assignment + "\n\t" + capture : capture,
                         1, "selected curve output", &error)) return fail(error);
  if (!composed && !ReplaceAllExactly(text, "g_ToneCurve", "g_ToneCapture", 2,
                                       "capture constants", &error)) return fail(error);
  if (CountOccurrences(text, "float3 larecomp_tone_input") != 1 ||
      CountOccurrences(text, "float3 larecomp_curve_output") != 1)
    return fail("tone capture inputs are missing or repeated");

  std::istringstream stream(text);
  std::vector<std::string> lines;
  for (std::string line; std::getline(stream, line);) lines.push_back(std::move(line));
  size_t output = 0, finish = 0;
  unsigned outputs = 0, finishes = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto first = lines[i].find_first_not_of(" \t");
    if (first == std::string::npos || std::string_view(lines[i]).substr(first, 7) != "oC0.xyz") continue;
    if (lines[i].find('=', first + 7) == std::string::npos) continue;
    if (lines[i].find("HdrFinish(") != std::string::npos) { finish = i; ++finishes; }
    else { output = i; ++outputs; }
  }
  if (outputs > 1 || finishes > 1 || (!finishes && outputs != 1) ||
      (finishes && outputs && finish <= output))
    return fail("tone capture final output is missing, repeated or out of order");
  lines.insert(lines.begin() + (finishes ? finish : output) + 1,
               "\toC0.xyz = g_ToneCapture.x < 1.5f ? larecomp_tone_input : larecomp_curve_output;");
  result.hlsl.clear();
  for (const auto& line : lines) result.hlsl += line + '\n';
  result.ok = true;
  return result;
}

inline VariantDef MakeToneCaptureVariant() {
  VariantDef def = MakeToneCurveVariantFromText({}, 0);
  def.feature = kFeatureToneCapture;
  def.name = "tone_capture";
  def.version = 1;
  def.transform = [](const VariantShader& shader, std::string_view hlsl, const StageContext& ctx) {
    const bool normal = shader.key == 0xBC5F0EED0A746DEAull;
    const auto view = shader.key == 0x3CBEFE8CCD0B259Eull ? ToneCurveView::kFog : ToneCurveView::kPolice;
    return TransformToneCapture(hlsl, ctx, normal, view);
  };
  return def;
}

}  // namespace larecomp::shaderpack

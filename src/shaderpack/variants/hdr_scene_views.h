#pragma once

#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "shaderpack/variants/hdr_scene.h"
#include "shaderpack/variants/stage_constants.h"
#include "shaderpack/variants/text_edit.h"
#include "shaderpack/variants/tone_curve_views.h"

namespace larecomp::shaderpack {

inline VariantTransformResult TransformViewHdr(std::string_view hlsl, std::string_view source,
                                                const StageContext& ctx, ToneCurveView view) {
  using namespace textedit;
  VariantTransformResult result;
  const auto fail = [&](const char* why) { result.error = why; return result; };
  std::string text = NormalizeNewlines(hlsl);
  const std::string shoulder = NormalizeNewlines(source);
  if (shoulder.empty() || CountOccurrences(text, "g_HdrScene") != 0)
    return fail("view HDR source is missing or already inserted");
  std::string error;
  static constexpr ConstantMember kMembers[] = {{"float4", "g_HdrScene"}};
  if (!DeclareConstants(text, ctx, "HDR scene constants.", kMembers, &error)) {
    result.error = std::move(error);
    return result;
  }
  static constexpr Piece kMain[] = {Lit("#ifndef __spirv__"), Ws(0), Lit("[shader(\"pixel\")]"), Ws(0),
                                     Lit("#endif"), Ws(0), Lit("void main(")};
  if (!ReplaceOnce(text, kMain, 0, 6, "pixel shader main",
                   [&](std::string_view group) { return shoulder + "\n" + std::string(group); }, &error)) {
    result.error = std::move(error);
    return result;
  }
  std::istringstream stream(text);
  std::vector<std::string> lines;
  for (std::string line; std::getline(stream, line);) lines.push_back(std::move(line));
  size_t white = 0, output = 0;
  unsigned whites = 0, outputs = 0;
  const auto has = [&](size_t i, std::string_view token) { return lines[i].find(token) != std::string::npos; };
  for (size_t i = 0; i < lines.size(); ++i) {
    if (has(i, "White.x") && has(i, "rcp(")) { white = i; ++whites; }
    const auto first = lines[i].find_first_not_of(" \t");
    if (first != std::string::npos && std::string_view(lines[i]).substr(first, 7) == "oC0.xyz" &&
        lines[i].find('=', first + 7) != std::string::npos) { output = i; ++outputs; }
  }
  if (whites != 1 || outputs != 1 || white + 25 >= lines.size() || output <= white + 25)
    return fail("view HDR curve or output anchor is missing or repeated");
  const bool fog = view == ToneCurveView::kFog;
  const size_t curve = white + (fog ? 9 : 24);
  if (fog) {
    if (!has(white + 6, "r2.z") || !has(white + 6, "r1.y") || !has(white + 7, "rcp(") ||
        !has(curve, "r0.xyw") || !has(curve, "r2.zxy")) return fail("fog HDR curve anchors differ");
  } else {
    if (!has(white + 21, "r3.z") || !has(white + 21, "r1.w") || !has(white + 22, "rcp(") ||
        !has(curve, "r1.x") || !has(curve, "r3.z") || !has(curve, "r1.y"))
      return fail("police HDR curve anchors differ");
  }
  lines.insert(lines.begin() + output + 1, "\toC0.xyz = HdrFinish(oC0.xyz);");
  lines.insert(lines.begin() + curve + 1, fog ? "\tr0.x = HdrToneLd(r1.y, White.x, g_HdrScene);"
                                               : "\tr1.x = HdrToneLd(r1.w, White.x, g_HdrScene);");
  for (const auto& line : lines) result.hlsl += line + '\n';
  result.ok = true;
  return result;
}

// Preserve the existing normal transform, version and source fingerprint.
inline void AddHdrSceneViews(VariantDef* def, std::string source) {
  def->pixel_shaders.push_back({"xrage_postfx__PSToneMapFogDistort", 0x3CBEFE8CCD0B259Eull});
  def->pixel_shaders.push_back({"xrage_postfx__PSToneMapFogPoliceCam", 0x8CD1E132C87ED1ABull});
  auto normal = std::move(def->transform);
  def->transform = [normal = std::move(normal), source = std::move(source)](
                       const VariantShader& shader, std::string_view hlsl, const StageContext& ctx) {
    if (shader.key == 0x3CBEFE8CCD0B259Eull) return TransformViewHdr(hlsl, source, ctx, ToneCurveView::kFog);
    if (shader.key == 0x8CD1E132C87ED1ABull) return TransformViewHdr(hlsl, source, ctx, ToneCurveView::kPolice);
    return normal(shader, hlsl, ctx);
  };
}

}  // namespace larecomp::shaderpack

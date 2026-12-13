#pragma once

#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "shaderpack/variants/tone_curve_preamble.h"
#include "shaderpack/variants/tone_curve_views.h"

namespace larecomp::shaderpack {

// Keep the tone map's sampling, bloom and finishing stages. The input is
// captured before its luminance/chromaticity conversion; the new curve is
// substituted after that conversion and before the bloom. Fail closed when
// the translated program no longer has this structure.
inline VariantTransformResult TransformNormalToneCurve(std::string_view hlsl, std::string_view source,
                                                        const StageContext& ctx) {
  VariantTransformResult failure;
  const auto fail = [&](const char* why) { failure.error = why; return failure; };
  const auto preamble = InsertToneCurvePreamble(hlsl, source, ctx);
  if (!preamble.ok) return preamble;
  const std::string& normalized = preamble.hlsl;
  if (textedit::CountOccurrences(normalized, "r3.z = r1.x * r0.z;") != 1 ||
      normalized.find("larecomp_tone_input") != std::string::npos) return fail("curve anchor is missing, repeated or already edited");
  std::istringstream stream(normalized);
  std::vector<std::string> lines;
  for (std::string line; std::getline(stream, line);) lines.push_back(std::move(line));
  size_t anchor = 0;
  while (anchor < lines.size() && lines[anchor].find("r3.z = r1.x * r0.z;") == std::string::npos) ++anchor;
  if (anchor < 17 || anchor + 23 >= lines.size()) return fail("curve is truncated");
  const auto has = [&](size_t i, std::string_view value) { return lines[i].find(value) != std::string::npos; };
  if (!has(anchor - 17, "r3.x =") || !has(anchor - 17, "dot(") || !has(anchor - 17, "r0.zxy") ||
      !has(anchor - 16, "r3.y =") || !has(anchor - 16, "dot(") || !has(anchor - 16, "r0.zxy") ||
      !has(anchor - 8, "r0.x =") || !has(anchor - 7, "r1.x =") ||
      !has(anchor - 7, "r0.x") || !has(anchor - 7, "r0.z")) return fail("curve input anchors differ");
  size_t output = 0;
  unsigned matches = 0;
  for (size_t i = anchor + 4; i + 3 < lines.size() && i < anchor + 24; ++i) {
    if (has(i, "r0.x =") && has(i, "dot(") && has(i + 1, "r0.y =") && has(i + 1, "dot(") &&
        has(i + 2, "r0.z =") && has(i + 2, "dot(") && has(i + 3, "r0.yzw =") && has(i + 3, "r2.xyz")) {
      output = i + 2;
      ++matches;
    }
  }
  if (matches != 1) return fail("curve output anchor is missing or repeated");
  lines.insert(lines.begin() + output + 1, "\tr0.xyz = SelectToneCurveForDraw(larecomp_tone_input, g_ToneCurve);");
  lines.insert(lines.begin() + anchor - 7, "\tlarecomp_tone_input *= r0.x;");
  lines.insert(lines.begin() + anchor - 17, "\tfloat3 larecomp_tone_input = r0.xyz;");
  std::string transformed;
  for (const auto& line : lines) transformed += line + '\n';
  VariantTransformResult result;
  result.ok = true;
  result.hlsl = std::move(transformed);
  return result;
}

inline VariantDef MakeToneCurveVariantFromText(std::string source, uint64_t fingerprint) {
  VariantDef def;
  def.feature = kFeatureToneCurve;
  def.name = "tone_curve";
  def.version = 2;
  def.input_xxh3 = fingerprint;
  def.pixel_shaders = {{"xrage_postfx__PSToneMap", 0xBC5F0EED0A746DEAull},
                       {"xrage_postfx__PSToneMapFogDistort", 0x3CBEFE8CCD0B259Eull},
                       {"xrage_postfx__PSToneMapFogPoliceCam", 0x8CD1E132C87ED1ABull}};
  def.vertex_shaders = {{"xrage_postfx__VS_ragePassThroughNoXform4TexOnly", 0xF097B3E9236CB05Aull},
                        {"xrage_postfx__VS_ragePassThroughNoXform4TexAndScrPos", 0xF25FA84098BACE43ull}};
  def.transform = [source = std::move(source)](const VariantShader& shader, std::string_view hlsl, const StageContext& ctx) {
    if (shader.key == 0x3CBEFE8CCD0B259Eull) return TransformViewToneCurve(hlsl, source, ctx, ToneCurveView::kFog);
    if (shader.key == 0x8CD1E132C87ED1ABull) return TransformViewToneCurve(hlsl, source, ctx, ToneCurveView::kPolice);
    return TransformNormalToneCurve(hlsl, source, ctx);
  };
  return def;
}

bool MakeToneCurveVariant(VariantDef* out, std::string* why);
}  // namespace larecomp::shaderpack

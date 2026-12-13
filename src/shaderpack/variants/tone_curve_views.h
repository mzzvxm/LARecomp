#pragma once

#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "shaderpack/variants/tone_curve_preamble.h"

namespace larecomp::shaderpack {

enum class ToneCurveView { kFog, kPolice };

// These views form their curve in different temporary registers. Locate the
// input, exposure and output independently and reject an unfamiliar program.
// The stand-ins in tone_curve_sources_test exercise the same structural checks.
inline VariantTransformResult TransformViewToneCurve(std::string_view hlsl, std::string_view source,
                                                      const StageContext& ctx, ToneCurveView view) {
  VariantTransformResult failure;
  const auto fail = [&](const char* why) { failure.error = why; return failure; };
  auto preamble = InsertToneCurvePreamble(hlsl, source, ctx);
  if (!preamble.ok) return preamble;
  if (preamble.hlsl.find("larecomp_tone_input") != std::string::npos)
    return fail("view curve is already edited");
  std::istringstream stream(preamble.hlsl);
  std::vector<std::string> lines;
  for (std::string line; std::getline(stream, line);) lines.push_back(std::move(line));
  size_t white = 0;
  unsigned whites = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (lines[i].find("White.x") != std::string::npos && lines[i].find("rcp(") != std::string::npos) {
      white = i;
      ++whites;
    }
  }
  if (whites != 1) return fail("view curve white is missing or repeated");
  if (white < 10 || white + 36 >= lines.size()) return fail("view curve is truncated");
  const auto has = [&](size_t i, std::string_view text) { return lines[i].find(text) != std::string::npos; };
  const auto assigns = [&](size_t i, std::string_view dest) {
    const auto first = lines[i].find_first_not_of(" \t");
    if (first == std::string::npos || std::string_view(lines[i]).substr(first, dest.size()) != dest) return false;
    const auto eq = lines[i].find('=', first + dest.size());
    return eq != std::string::npos && lines[i].find_first_not_of(" \t", first + dest.size()) == eq;
  };
  const bool fog = view == ToneCurveView::kFog;
  const size_t input = fog ? white - 10 : white + 2;
  const size_t exposure = fog ? white - 1 : white + 5;
  if (fog) {
    if (!has(white - 10, "r2.x") || !has(white - 10, "dot(") || !has(white - 10, "r0.zxy") ||
        !has(white - 9, "r2.y") || !has(white - 9, "dot(") || !has(white - 9, "r0.zxy") ||
        !has(white - 2, "r0.y") || !has(white - 2, "ps") ||
        !has(white - 1, "r1.y") || !has(white - 1, "r0.z") || !has(white - 1, "r0.y")) {
      return fail("fog curve input anchors differ");
    }
  } else {
    if (!has(white - 1, "r1.xyz") || !has(white + 2, "r0.x") || !has(white + 2, "dot(") ||
        !has(white + 2, "r1.zxy") || !has(white + 4, "r0.z") || !has(white + 4, "ps") ||
        !has(white + 5, "r0.y") || !has(white + 5, "dot(") || !has(white + 5, "r1.xyz") ||
        !has(white + 9, "r1.w") || !has(white + 9, "r0.z")) {
      return fail("police curve input anchors differ");
    }
  }
  size_t output = 0;
  unsigned matches = 0;
  for (size_t i = white + 15; i + 3 < lines.size() && i < white + 40; ++i) {
    if (assigns(i, "r0.y") && has(i, "dot(") && assigns(i + 1, "r0.z") && has(i + 1, "dot(") &&
        assigns(i + 2, "r0.w") && has(i + 2, "dot(") && assigns(i + 3, "r0.x") && has(i + 3, "dot(")) {
      output = i + 3;
      ++matches;
    }
  }
  if (matches != 1) return fail("view curve output anchor is missing or repeated");
  lines.insert(lines.begin() + output, "\tr0.yzw = SelectToneCurveForDraw(larecomp_tone_input, g_ToneCurve);");
  lines.insert(lines.begin() + exposure, fog ? "\tlarecomp_tone_input *= r0.y;" : "\tlarecomp_tone_input *= r0.z;");
  lines.insert(lines.begin() + input, fog ? "\tfloat3 larecomp_tone_input = r0.xyz;" : "\tfloat3 larecomp_tone_input = r1.xyz;");
  std::string transformed;
  for (const auto& line : lines) transformed += line + '\n';
  VariantTransformResult result;
  result.ok = true;
  result.hlsl = std::move(transformed);
  return result;
}

}  // namespace larecomp::shaderpack

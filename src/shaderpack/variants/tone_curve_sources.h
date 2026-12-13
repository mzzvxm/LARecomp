#pragma once

#include <array>
#include <string>
#include <string_view>
#include <utility>

#include "shaderpack/variants/text_edit.h"

namespace larecomp::shaderpack {

// Resolve the selector's three local includes into a single portable shader
// text. The pack may fingerprint this result and compile it without depending
// on source files on the player's machine. Reject missing or duplicate anchors
// rather than silently emitting a partial curve set.
inline bool FlattenToneCurveSources(std::string_view selector, std::string_view gt7,
                                    std::string_view aces, std::string_view agx,
                                    std::string* output, std::string* error) {
  const std::array<std::string_view, 3> anchors = {
      "#include \"tone_curve_gt7.hlsli\"", "#include \"tone_curve_aces.hlsli\"",
      "#include \"tone_curve_agx.hlsli\""};
  const std::array<std::string_view, 3> sources = {gt7, aces, agx};
  std::string text = textedit::NormalizeNewlines(selector);
  for (size_t i = 0; i < anchors.size(); ++i) {
    const auto first = text.find(anchors[i]);
    if (sources[i].empty() || first == std::string::npos || text.find(anchors[i], first + anchors[i].size()) != std::string::npos) {
      *error = "tone curve source missing or include anchor is not unique";
      output->clear();
      return false;
    }
    text.replace(first, anchors[i].size(), textedit::NormalizeNewlines(sources[i]));
  }
  if (text.find("#include") != std::string::npos) {
    *error = "tone curve source contains an unresolved include";
    output->clear();
    return false;
  }
  *output = std::move(text);
  error->clear();
  return true;
}

}  // namespace larecomp::shaderpack

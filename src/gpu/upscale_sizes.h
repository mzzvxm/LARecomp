#pragma once

#include <optional>

#include "render_scale.h"
#include "upscale_modes.h"

namespace mcla::gpu {

struct UpscaleExtent {
  uint32_t width = 0;
  uint32_t height = 0;
  bool operator==(const UpscaleExtent&) const = default;
};

inline UpscaleExtent UpscaleSizeAt(Scale scale, UpscaleExtent guest) {
  return {scale.Edge(guest.width), scale.Edge(guest.height)};
}

struct XeSSInputLimits {
  UpscaleExtent optimal;
  UpscaleExtent minimum;
  UpscaleExtent maximum;

  bool Contains(UpscaleExtent size) const {
    return minimum.width <= size.width && size.width <= maximum.width &&
           minimum.height <= size.height && size.height <= maximum.height;
  }
};

enum class UpscaleSizeVerdict { kReady, kNotReady, kRefused };

struct UpscaleSizing {
  SceneScaleChoice scene;
  UpscaleExtent render;
  UpscaleSizeVerdict verdict = UpscaleSizeVerdict::kReady;
};

// A missing or refused XeSS answer carries the plain scene size. Only kReady
// permits the caller to use the result for an upscaler.
inline UpscaleSizing SolveUpscaleSize(Scale output, UpscaleExtent guest, Upscaler upscaler,
                                      UpscaleMode mode,
                                      const std::optional<XeSSInputLimits>& limits = {}) {
  const bool xess = upscaler == Upscaler::kXeSS;
  const double ratio = xess || upscaler == Upscaler::kOff ? 1.0
                                                        : upscale_modes::InfoOf(upscaler, mode).ratio;
  UpscaleSizing sizing{detail::RoundSceneRatio(output, ratio), {}};
  sizing.render = UpscaleSizeAt(sizing.scene.scale, guest);
  if (!xess) return sizing;
  if (!limits) {
    sizing.verdict = UpscaleSizeVerdict::kNotReady;
    return sizing;
  }
  sizing.verdict = UpscaleSizeVerdict::kRefused;
  // A temporal output can be larger than the ordinary scene-scale cap. Keep
  // the old scene range for smaller outputs, but allow a larger output to
  // supply a correspondingly larger XeSS input.
  const Scale scene_cap = std::max(kMaxPlayerRenderScale, output);
  // The scene search is linear in twentieths. Bound it when a caller supplies
  // an invalid scale, so it cannot run for billions of iterations.
  if (output < kMinSceneScale || output.n > UINT16_MAX || !guest.width || !guest.height ||
      !limits->minimum.width || !limits->minimum.height || !limits->Contains(limits->optimal)) {
    return sizing;
  }
  // An optimum outside the scene grid makes the mode unavailable at this output.
  const auto floor = UpscaleSizeAt(kMinSceneScale, guest);
  const auto cap = UpscaleSizeAt(scene_cap, guest);
  const auto optimum = limits->optimal;
  if (optimum.width < floor.width || optimum.height < floor.height ||
      optimum.width > cap.width || optimum.height > cap.height) {
    return sizing;
  }
  // Native AA permits exactly the output pair. For other modes search the
  // common scale grid in order so equal width distances select the larger scale.
  const bool native = mode == UpscaleMode::kNativeAa;
  const Scale first = native ? output : kMinSceneScale;
  const Scale last = native ? output : scene_cap;
  uint32_t nearest = UINT32_MAX;
  for (uint32_t n = first.n; n <= last.n; ++n) {
    const UpscaleExtent candidate = UpscaleSizeAt(Scale{n}, guest);
    if (!limits->Contains(candidate)) continue;
    const uint32_t w = limits->optimal.width;
    const uint32_t distance = candidate.width > w ? candidate.width - w : w - candidate.width;
    if (distance > nearest) continue;
    sizing.scene.scale = Scale{n};
    sizing.scene.ratio = sizing.scene.actual_ratio(output);
    sizing.render = candidate;
    sizing.verdict = UpscaleSizeVerdict::kReady;
    nearest = distance;
    if (candidate == limits->optimal) break;
  }
  return sizing;
}

inline UpscaleSizing SolveStartUpscaleSize(Scale output, UpscaleExtent guest, const StartUpscale& start,
                                           const std::optional<XeSSInputLimits>& limits = {}) {
  return SolveUpscaleSize(output, guest, start.runs ? start.upscaler : Upscaler::kOff, start.mode,
                          limits);
}

struct XeSSModeVerdicts {
  uint32_t refused = 0;
  uint32_t pending = 0;
};

template <typename ReadLimits>
XeSSModeVerdicts SolveXeSSModeVerdicts(Scale output, UpscaleExtent guest, ReadLimits read) {
  XeSSModeVerdicts result;
  for (const auto& entry : upscale_modes::kXeSSModes) {
    const auto verdict = SolveUpscaleSize(output, guest, Upscaler::kXeSS, entry.mode,
                                          read(UpscaleSizeAt(output, guest), entry.mode)).verdict;
    const uint32_t bit = 1u << uint32_t(entry.mode);
    if (verdict == UpscaleSizeVerdict::kRefused) result.refused |= bit;
    if (verdict == UpscaleSizeVerdict::kNotReady) result.pending |= bit;
  }
  return result;
}

}  // namespace mcla::gpu

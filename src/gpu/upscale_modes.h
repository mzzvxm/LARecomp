#pragma once
// ===========================================================================
// MCLA GPU renderer -- the upscalers' choices, quality modes and startup state
// ===========================================================================
// The temporal system reads mcla_gpu_upscaler, mcla_gpu_fsr31_mode, mcla_gpu_fsr4_mode,
// mcla_gpu_dlss_mode and mcla_gpu_xess_mode at each frame boundary (ReadUpscalerChoice). Live
// changes take effect between frames (UpdatePath, SwitchPath). The XeSS mode is saved for use
// when a XeSS backend is available.
//
// ParseUpscaler and ParseMode read setting words in any case. CvarValue gives the saved provider
// word and Name gives its display name. InfoOf looks up a mode's setting word, name, render
// percentage and output-to-render ratio. Runs checks whether the provider offers the mode. The
// backend can further restrict the mode at particular render sizes.
//
// SolveUpscaleSize (upscale_sizes.h) computes the scene size for the selected provider and mode.
// upscale_modes_test links ReXGlue for the real settings reader and Plume for the backend
// interface so it can exercise startup sizing and publication without creating a GPU device.
// ===========================================================================

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "gpu.h"

namespace mcla::gpu::upscale_modes {

// These providers can affect startup sizing before their runtime probe finishes.
constexpr bool HasStartupPath(Upscaler upscaler, bool xess_probe_enabled = false) {
#if defined(__APPLE__)
  if (upscaler == Upscaler::kMetalFx) return true;
#endif
  return upscaler == Upscaler::kFsr31 || upscaler == Upscaler::kFsr4 ||
         upscaler == Upscaler::kDlss || (upscaler == Upscaler::kXeSS && xess_probe_enabled);
}

// FidelityFX keeps failure and memory estimates separately for its two providers.
constexpr std::optional<size_t> FsrIndex(Upscaler upscaler) {
  switch (upscaler) {
    case Upscaler::kFsr31: return 0;
    case Upscaler::kFsr4: return 1;
    default: return std::nullopt;
  }
}

// AMD's names and ratios (FSR 3.1 and FSR 4).
inline constexpr ModeInfo kFsrModes[kFsrModeCount] = {
    {"native_aa", "NATIVE AA", 100, 1.0},
    {"quality", "QUALITY", 67, 1.5},
    {"balanced", "BALANCED", 59, 1.7},
    {"performance", "PERFORMANCE", 50, 2.0},
    {"ultra_performance", "ULTRA PERFORMANCE", 33, 3.0},
};
// NVIDIA's: DLAA, Quality 66.7%, Balanced 58%, Performance 50%, Ultra Performance 33.3% of the
// output per direction (the sizes slDLSSGetOptimalSettings gives; the backend checks the scene's
// size against the range it reports).
inline constexpr ModeInfo kDlssModes[kDlssModeCount] = {
    {"dlaa", "DLAA", 100, 1.0},
    {"quality", "QUALITY", 67, 1.5},
    {"balanced", "BALANCED", 58, 1.0 / 0.58},
    {"performance", "PERFORMANCE", 50, 2.0},
    {"ultra_performance", "ULTRA PERFORMANCE", 33, 3.0},
};

struct XeSSMode {
  UpscaleMode mode;
  ModeInfo info;
};
// Quality order differs from the shared enum order. Ratios here are nominal.
inline constexpr XeSSMode kXeSSModes[] = {
    {UpscaleMode::kNativeAa, {"native_aa", "NATIVE AA", 100, 1.0}},
    {UpscaleMode::kUltraQualityPlus, {"ultra_quality_plus", "ULTRA QUALITY PLUS", 77, 1.3}},
    {UpscaleMode::kUltraQuality, {"ultra_quality", "ULTRA QUALITY", 67, 1.5}},
    {UpscaleMode::kQuality, {"quality", "QUALITY", 59, 1.7}},
    {UpscaleMode::kBalanced, {"balanced", "BALANCED", 50, 2.0}},
    {UpscaleMode::kPerformance, {"performance", "PERFORMANCE", 43, 2.3}},
    {UpscaleMode::kUltraPerformance, {"ultra_performance", "ULTRA PERFORMANCE", 33, 3.0}},
};

inline std::string Lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return out;
}

inline const ModeInfo& InfoOf(Upscaler upscaler, UpscaleMode mode) {
  const size_t index = size_t(mode);
  if (upscaler == Upscaler::kDlss) {
    return kDlssModes[index < kDlssModeCount ? index : 0];
  }
  if (upscaler == Upscaler::kXeSS) {
    for (const XeSSMode& entry : kXeSSModes) {
      if (entry.mode == mode) {
        return entry.info;
      }
    }
    return kXeSSModes[0].info;
  }
  return kFsrModes[index < kFsrModeCount ? index : 0];
}

// The word the setting holds for an upscaler.
inline const char* CvarValue(Upscaler upscaler) {
  switch (upscaler) {
    case Upscaler::kFsr31: return "fsr31";
    case Upscaler::kFsr4: return "fsr4";
    case Upscaler::kDlss: return "dlss";
    case Upscaler::kXeSS: return "xess";
#if defined(__APPLE__)
    case Upscaler::kMetalFx: return "metalfx";
#endif
    default: return "off";
  }
}

inline const char* Name(Upscaler upscaler) {
  switch (upscaler) {
    case Upscaler::kFsr31: return "FSR 3.1";
    case Upscaler::kFsr4: return "FSR 4";
    case Upscaler::kDlss: return "DLSS";
    case Upscaler::kXeSS: return "XeSS";
#if defined(__APPLE__)
    case Upscaler::kMetalFx: return "MetalFX";
#endif
    default: return "OFF";
  }
}

// The setting's word as an upscaler, in any case. The older FSR spellings are accepted.
inline bool ParseUpscaler(std::string_view text, Upscaler* out) {
  const std::string value = Lower(text);
  *out = Upscaler::kOff;
  if (value == "fsr31" || value == "fsr3.1" || value == "fsr 3.1") {
    *out = Upscaler::kFsr31;
    return true;
  }
  if (value == "fsr4" || value == "fsr 4") {
    *out = Upscaler::kFsr4;
    return true;
  }
  if (value == "dlss") {
    *out = Upscaler::kDlss;
    return true;
  }
  if (value == "xess") {
    *out = Upscaler::kXeSS;
    return true;
  }
#if defined(__APPLE__)
  if (value == "metalfx") { *out = Upscaler::kMetalFx; return true; }
#endif
  return value == "off" || value.empty();
}

// DLSS saves Native AA as dlaa. FSR and XeSS use native_aa. An unknown word reads as Native AA.
inline bool ParseMode(std::string_view text, UpscaleMode* out) {
  const std::string value = Lower(text);
  *out = UpscaleMode::kNativeAa;
  if (value == "dlaa") {  // DLSS's name for the first mode
    return true;
  }
  for (const XeSSMode& entry : kXeSSModes) {
    if (value == entry.info.cvar) {
      *out = entry.mode;
      return true;
    }
  }
  return false;
}

// Provider mode compatibility. Device availability and render size are checked separately.
inline constexpr bool Runs(Upscaler upscaler, UpscaleMode mode) {
  switch (upscaler) {
    case Upscaler::kFsr31:
    case Upscaler::kFsr4: return size_t(mode) < kFsrModeCount;
#if defined(__APPLE__)
    case Upscaler::kMetalFx: return size_t(mode) < kFsrModeCount;
#endif
    case Upscaler::kDlss: return size_t(mode) < kDlssModeCount;
    case Upscaler::kXeSS:
      for (const XeSSMode& entry : kXeSSModes) {
        if (entry.mode == mode) {
          return true;
        }
      }
      return false;
    default: return false;
  }
}

// The startup decision is published in one atomic word. Its mode is the saved choice even when
// the provider cannot run. Only a running provider affects the scene ratio.
inline constexpr uint32_t kStartUpscalerShift = 4;
inline constexpr uint32_t kStartUpscalerMask = 0x7u;
inline constexpr uint32_t kStartModeShift = 8;
inline constexpr uint32_t kStartModeMask = 0xfu;
static_assert(uint32_t(Upscaler::kCount) <= kStartUpscalerMask + 1);
static_assert(uint32_t(UpscaleMode::kCount) <= kStartModeMask + 1);

inline constexpr uint32_t PackStartUpscale(const StartUpscale& start) {
  return uint32_t(start.decided) | uint32_t(start.probed) << 1 | uint32_t(start.runs) << 2 |
         uint32_t(start.upscaler) << kStartUpscalerShift | uint32_t(start.mode) << kStartModeShift;
}

inline StartUpscale UnpackStartUpscale(uint32_t word) {
  StartUpscale start;
  start.decided = (word & 1u) != 0;
  start.probed = (word & 2u) != 0;
  start.runs = (word & 4u) != 0;
  const uint32_t choice = (word >> kStartUpscalerShift) & kStartUpscalerMask;
  const uint32_t mode = (word >> kStartModeShift) & kStartModeMask;
  start.upscaler = choice < uint32_t(Upscaler::kCount) ? Upscaler(choice) : Upscaler::kOff;
  start.mode = mode < uint32_t(UpscaleMode::kCount) ? UpscaleMode(mode) : UpscaleMode::kNativeAa;
  start.ratio = start.runs ? InfoOf(start.upscaler, start.mode).ratio : 1.0;
  return start;
}

struct ChoiceKey {
  Upscaler chosen = Upscaler::kOff;
  Upscaler effective = Upscaler::kOff;
  bool probed = false;
  bool has_backend = false;
  bool operator==(const ChoiceKey&) const = default;
};

struct RetryKey {
  Upscaler upscaler = Upscaler::kOff;
  UpscaleMode mode = UpscaleMode::kNativeAa;
  uint32_t output_scale = 0;
  bool operator==(const RetryKey&) const = default;
};

// ---- what says that a live change is being applied ------------------------------------------------

// A change that could not be made is asked again after a while, and each try ends the way the last
// one did: the word is for a change's first try only, so it does not flash at every retry.
constexpr bool SwitchingShown(bool retry_due, bool failed_before) { return retry_due && !failed_before; }

// The settings panel's line. Without video memory room the backend keeps trying and nothing is about
// to change on screen, so the line does not promise a switch.
constexpr bool PanelSaysApplying(bool switching, bool no_room) { return switching && !no_room; }

}  // namespace mcla::gpu::upscale_modes

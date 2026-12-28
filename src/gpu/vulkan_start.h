#pragma once
// ===========================================================================
// The Vulkan start: which starts touch it, the AMD layer guard and the preflight check
// ===========================================================================
// Rules that need no game or driver (standard library only, gpu/renderer_choice_test.cpp).
//
// A native start must not load vulkan-1.dll on Direct3D 12: the loader loads every ICD and
// implicit layer in the process, and a driver or layer that misbehaves there can stop the
// process in loader code that calls abort() (0xC0000409). The XENIA renderer's adapter settings
// are the only reason an ordinary start used to load Vulkan; they are probed only when the
// XENIA renderer will actually run, and only for the API it will use.
//
// The child preflight and the layer switch are Windows-only: elsewhere Vulkan is the only
// graphics API (so a failed check has no fallback, and on Android /proc/self/exe is not this
// program), and the AMD layer is a Windows implicit layer.
//
// An old AMD driver installs an implicit "switchable graphics" Vulkan layer that breaks device
// enumeration on PCs with an AMD GPU beside another card. The layer's manifest gives this
// variable as its switch; setting it before the loader starts leaves an explicit value alone.

#include <cstdlib>
#include <string_view>

#include "renderer_choice.h"

namespace mcla::gpu::vulkan_start {

inline constexpr const char* kAmdSwitchableEnv = "DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1";
inline constexpr const char* kChildProbeFlag = "mcla_vulkan_start_probe";
inline constexpr int kProbeTimeoutMs = 10000;

// The child preflight is only useful where Vulkan can still lose to another graphics API:
// Windows with Direct3D 12 compiled in. Everywhere else Vulkan is opened directly, as before.
constexpr bool NeedsVulkanStartCheck(bool windows, bool direct3d12_compiled) {
  return windows && direct3d12_compiled;
}

struct Probes {
  bool d3d12 = false;
  bool vulkan = false;
  bool operator==(const Probes&) const = default;
};

// Which graphics adapters the XENIA renderer's init-only defaults ask for. LARecomp's own renderer
// (the normal start on Direct3D 12 and Vulkan) asks for neither: it makes its device later.
constexpr Probes ProbesForDriver(std::string_view gpu_driver, bool windows) {
  if (RendererChoiceOf(gpu_driver) != RendererChoice::kXenia) {
    return {};
  }
  if (gpu_driver == "d3d12") return {true, false};
  if (gpu_driver == "vulkan") return {false, true};
  if (gpu_driver == "any") return windows ? Probes{true, false} : Probes{false, true};
  return {};  // null, or a word the SDK refuses
}

// True when the process has no value yet: a value the player set stays as it is.
constexpr bool NeedsAmdSwitchableLayerDisable(const char* existing) {
  return existing == nullptr || existing[0] == '\0';
}

enum class ProbeStatus {
  kPassed,      // the child made an instance and a device
  kFailed,      // the child said Vulkan could not be started
  kCrashed,     // the child ended from a crash or an abort (a fail-fast code, or a signal)
  kTimedOut,    // the child did not finish in time
  kNotStarted,  // the check itself could not be started: no verdict
};

// The child probe returns 0 for success and 1 for a clean refusal. Any other exit code (a
// Windows exception code such as 0xC0000409) is a crash.
constexpr ProbeStatus ClassifyProbe(int exit_code, bool timed_out, bool spawn_failed) {
  if (spawn_failed) return ProbeStatus::kNotStarted;
  if (timed_out) return ProbeStatus::kTimedOut;
  if (exit_code == 0) return ProbeStatus::kPassed;
  if (exit_code == 1) return ProbeStatus::kFailed;
  return ProbeStatus::kCrashed;
}

// If the check could not run, Vulkan is tried as before: only a check that ran and did not pass
// holds the backend back.
constexpr bool ProbeAllowsVulkan(ProbeStatus status) {
  return status == ProbeStatus::kPassed || status == ProbeStatus::kNotStarted;
}

constexpr std::string_view ProbeFailureReason(ProbeStatus status) {
  switch (status) {
    case ProbeStatus::kFailed:
      return "the Vulkan driver could not make an instance and device";
    case ProbeStatus::kCrashed:
      return "the Vulkan loader or a Vulkan layer stopped itself during the Vulkan start check";
    case ProbeStatus::kTimedOut:
      return "the Vulkan start check did not finish in time";
    case ProbeStatus::kNotStarted:
    case ProbeStatus::kPassed:
      break;
  }
  return "";
}

}  // namespace mcla::gpu::vulkan_start

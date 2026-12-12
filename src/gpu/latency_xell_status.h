#pragma once

#include "fg_xess_status.h"

#include <atomic>
#include <cstdint>
#include <optional>
#include <string_view>

namespace mcla::gpu::latency {

enum class XellReason : uint8_t {
  kUnknown, kReady, kWindows, kD3d12, kNeedsFg, kDevice, kDriver,
  kFiles, kDisplay, kDisplayUnknown, kFailed, kPending, kNeedsWindow,
};

constexpr XellReason XellAdapterReason(bool intel, std::string_view name) {
  return !intel ? XellReason::kNeedsFg : name.find("Arc") == std::string_view::npos
                                             ? XellReason::kDevice : XellReason::kUnknown;
}

constexpr bool XellFgProbeAccepted(bool created, XellReason failure) { return created || failure == XellReason::kFailed; }

struct XellAvailability {
  XellReason reason = XellReason::kUnknown;
  bool required = false;
  bool running = false;
  bool fg_usable = false;
  std::optional<bool> display_same;
  std::optional<bool> fg_capability;
  XellReason probe_reason = XellReason::kUnknown;
};

class XellFgProbeState {
 public:
  void Publish(bool available) {
    if (available) { value_.store(1, std::memory_order_release); return; }
    int8_t unknown = -1;
    value_.compare_exchange_strong(unknown, int8_t{0}, std::memory_order_release, std::memory_order_relaxed);
  }
  std::optional<bool> Read() const {
    const auto value = value_.load(std::memory_order_acquire);
    return value < 0 ? std::nullopt : std::optional{value != 0};
  }
  void Reset() { value_.store(-1, std::memory_order_release); }
 private:
  std::atomic<int8_t> value_{-1};
};

constexpr bool XellFgUsable(bool context_present, bool stopped, bool failed) {
  return context_present && !stopped && !failed;
}
constexpr bool XellNeedsPassThrough(bool debug, bool fg_capable) { return debug || fg_capable; }
constexpr bool XellNeedsPassThrough(bool debug, const XessFgAvailability& fg) {
  return XellNeedsPassThrough(debug, XessCapability(fg) == XessFgReason::kReady);
}
constexpr bool XellStandaloneListed(XellReason reason) {
  return reason == XellReason::kReady || reason == XellReason::kPending ||
         reason == XellReason::kDisplay || reason == XellReason::kDisplayUnknown ||
         reason == XellReason::kDevice || reason == XellReason::kDriver || reason == XellReason::kFiles ||
         reason == XellReason::kFailed || reason == XellReason::kNeedsWindow;
}

constexpr XellReason XellProbeResult(XellReason adapter, bool refused, bool created, XellReason failure) {
  if (adapter == XellReason::kNeedsFg || adapter == XellReason::kDevice) return adapter;
  if (!created) return failure;
  return refused ? XellReason::kDevice : XellReason::kReady;
}

constexpr XellReason XellCapabilityReason(XellReason reason) {
  return reason == XellReason::kDisplayUnknown ? XellReason::kReady : reason;
}

constexpr XellReason ResolveXellReason(XellReason probe, bool known, bool same, bool failed) {
  probe = XellCapabilityReason(probe);
  if (probe != XellReason::kReady) return probe;
  if (failed) return XellReason::kFailed;
  if (known && !same) return XellReason::kDisplay;
  return XellReason::kReady;
}

constexpr const char* XellReasonText(XellReason reason) {
  switch (reason) {
    case XellReason::kWindows: return "XeSS requires Windows";
    case XellReason::kD3d12: return "Requires Direct3D 12";
    case XellReason::kNeedsFg: return "XeLL requires XeSS frame generation on this GPU";
    case XellReason::kDevice: return "This Intel GPU does not support XeLL";
    case XellReason::kDriver: return "Update the graphics driver";
    case XellReason::kFiles: return "Run Setup to install the Intel XeSS files";
    case XellReason::kDisplay: return "Connect the display to the graphics card running the game";
    case XellReason::kDisplayUnknown: return "Checking the display connection";
    case XellReason::kFailed: return "Could not start XeLL";
    case XellReason::kPending: return "XeLL support has not been confirmed";
    case XellReason::kNeedsWindow: return "Start the game once to check";
    default: return "";
  }
}

}  // namespace mcla::gpu::latency

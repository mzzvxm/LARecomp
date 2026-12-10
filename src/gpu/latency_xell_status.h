#pragma once

#include <atomic>
#include <cstdint>

namespace mcla::gpu::latency {

enum class XellReason : uint8_t {
  kUnknown, kReady, kWindows, kD3d12, kNeedsFg, kDevice, kDriver,
  kFiles, kDisplay, kDisplayUnknown, kFailed, kPending,
};

struct XellAvailability {
  XellReason reason = XellReason::kUnknown;
  bool required = false;
  bool running = false;
  bool fg_usable = false;
};

constexpr bool XellFgUsable(bool context_present, bool stopped, bool failed) {
  return context_present && !stopped && !failed;
}
constexpr bool XellNeedsPassThrough(bool debug, bool fg_capable) { return debug || fg_capable; }
constexpr bool XellStandaloneListed(XellReason reason) {
  return reason == XellReason::kReady || reason == XellReason::kPending ||
         reason == XellReason::kDisplay || reason == XellReason::kDisplayUnknown ||
         reason == XellReason::kDevice || reason == XellReason::kDriver || reason == XellReason::kFiles ||
         reason == XellReason::kFailed;
}

constexpr XellReason XellProbeResult(XellReason adapter, bool refused, bool created, XellReason failure) {
  if (adapter == XellReason::kNeedsFg) return adapter;
  if (!created) return failure;
  return refused ? XellReason::kUnknown : XellReason::kReady;
}

class XellConfirmation {
 public:
  void Observe(bool owned, bool proxy, bool failed) {
    if (failed) Reset();
    else if (owned && !proxy) confirmed_.store(true, std::memory_order_release);
  }
  void Reset() { confirmed_.store(false, std::memory_order_release); }
  bool Confirmed() const { return confirmed_.load(std::memory_order_acquire); }

 private:
  std::atomic<bool> confirmed_{false};
};

constexpr XellReason ResolveXellReason(XellReason probe, bool known, bool same, bool failed, bool confirmed) {
  if (probe != XellReason::kReady) return probe;
  if (failed) return XellReason::kFailed;
  if (!known) return XellReason::kDisplayUnknown;
  if (!same) return XellReason::kDisplay;
  return confirmed ? XellReason::kReady : XellReason::kPending;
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
    default: return "";
  }
}

}  // namespace mcla::gpu::latency

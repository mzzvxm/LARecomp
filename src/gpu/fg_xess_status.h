#pragma once

#include <atomic>
#include <cstdint>

namespace mcla::gpu {

enum class XessFgReason : uint8_t {
  kUnknown, kProbing, kReady, kWindows, kD3d12, kFiles, kLatency,
  kDevice, kDriver, kMemory, kFailed, kDeviceLost, kNeedsWindow,
};

enum class XessProxyFailure : uint8_t {
  kRebuild, kPresent, kHdr, kSuspend, kPacing, kMultiplier, kProxyLost, kDrain, kInstall, kRecreate,
};

constexpr XessFgReason XessProxyFailureReason(XessProxyFailure failure, bool device_lost) {
  if (device_lost) return XessFgReason::kDeviceLost;
  return failure == XessProxyFailure::kPacing ? XessFgReason::kLatency : XessFgReason::kFailed;
}

constexpr bool MayClearXessAttempt(bool selected, bool proxy_active) {
  return !selected && !proxy_active;
}

struct XessFgAvailability {
  XessFgReason reason = XessFgReason::kUnknown;
  uint8_t device_max = 0;
  uint8_t maximum = 0;
  uint8_t multiplier = 0;
  bool running = false;
  XessFgReason capability = XessFgReason::kUnknown;
  XessFgReason probe = XessFgReason::kUnknown;
};

// XeSS's `running` means "generating now": its present proxy stops generating on a frame with no depth and motion vectors, which
// every frame of a menu is. An installed proxy (it has a multiplier) that is not running rests; one not installed yet is still
// being set up.
constexpr bool XessFgResting(XessFgAvailability status) { return !status.running && status.multiplier != 0; }

constexpr XessFgReason XessCapability(XessFgAvailability status) {
  return status.capability == XessFgReason::kUnknown ? status.reason : status.capability;
}

constexpr XessFgReason XessProbedCapability(XessFgAvailability status) {
  return status.probe == XessFgReason::kUnknown ? XessCapability(status) : status.probe;
}

constexpr const char* XessFgReasonText(XessFgReason reason) {
  switch (reason) {
    case XessFgReason::kProbing: return "Starting XeSS frame generation";
    case XessFgReason::kWindows: return "XeSS requires Windows";
    case XessFgReason::kD3d12: return "Requires Direct3D 12";
    case XessFgReason::kFiles: return "Run Setup to install the Intel XeSS files";
    case XessFgReason::kLatency: return "XeLL is unavailable";
    case XessFgReason::kDevice: return "This graphics card does not support XeSS frame generation";
    case XessFgReason::kDriver: return "Update the graphics driver";
    case XessFgReason::kMemory: return "Not enough video memory";
    case XessFgReason::kFailed: return "Could not start XeSS";
    case XessFgReason::kDeviceLost: return "Graphics device lost";
    case XessFgReason::kNeedsWindow: return "Start the game once to check";
    default: return "";
  }
}

// Publish one coherent snapshot to the menu and machine-facts readers.
class XessFgStatus {
 public:
  XessFgAvailability Read() const {
    const uint64_t v = value_.load(std::memory_order_acquire);
    return {XessFgReason(v & 0xff), uint8_t(v >> 8), uint8_t(v >> 16),
            uint8_t(v >> 24), (v & (uint64_t{1} << 32)) != 0, XessFgReason((v >> 40) & 0xff),
            XessFgReason((v >> 48) & 0xff)};
  }
  void SetProbe(XessFgReason reason, uint8_t device_max = 0, uint8_t maximum = 0) {
    value_.store(uint64_t(reason) | uint64_t(device_max) << 8 | uint64_t(maximum) << 16 |
                     uint64_t(reason) << 40 | uint64_t(reason) << 48, std::memory_order_release);
  }
  void Set(XessFgReason reason, uint8_t device_max = 0, uint8_t maximum = 0,
           uint8_t multiplier = 0, bool running = false) {
    uint64_t value = value_.load(std::memory_order_relaxed);
    do {
      auto capability = XessFgReason((value >> 40) & 0xff);
      auto probe = XessFgReason((value >> 48) & 0xff);
      if (reason == XessFgReason::kUnknown) probe = reason;
      else if ((probe == XessFgReason::kUnknown || probe == XessFgReason::kProbing) &&
               reason != XessFgReason::kProbing) probe = reason;
      const bool retained = capability == XessFgReason::kReady && reason != XessFgReason::kDeviceLost &&
                            reason != XessFgReason::kUnknown;
      if (!retained) capability = reason;
      const uint8_t device = device_max ? device_max : retained ? uint8_t(value >> 8) : 0;
      const uint8_t limit = maximum ? maximum : retained ? uint8_t(value >> 16) : 0;
      const uint64_t next = uint64_t(reason) | uint64_t(device) << 8 | uint64_t(limit) << 16 |
                            uint64_t(multiplier) << 24 | uint64_t(running) << 32 | uint64_t(capability) << 40 |
                            uint64_t(probe) << 48;
      if (value_.compare_exchange_weak(value, next, std::memory_order_release,
                                       std::memory_order_relaxed)) return;
    } while (true);
  }
  void ClearAttempt() {
    uint64_t value = value_.load(std::memory_order_relaxed);
    do {
      if (XessFgReason((value >> 40) & 0xff) != XessFgReason::kReady) return;
      const uint64_t next = (value & ~((uint64_t{1} << 33) - 1)) |
                            (value & (uint64_t{0xffff} << 8)) | uint64_t(XessFgReason::kReady);
      if (value_.compare_exchange_weak(value, next, std::memory_order_release,
                                       std::memory_order_relaxed)) return;
    } while (true);
  }
  void SetRunning(bool running) {
    uint64_t value = value_.load(std::memory_order_relaxed);
    constexpr uint64_t kRunning = uint64_t{1} << 32;
    do {
      const bool ready = XessFgReason(value & 0xff) == XessFgReason::kReady;
      const uint64_t next = (value & ~kRunning) | (ready && running ? kRunning : 0);
      if (next == value) return;
      if (value_.compare_exchange_weak(value, next, std::memory_order_release,
                                      std::memory_order_relaxed)) return;
    } while (true);
  }

  void ClearEffective() {
    value_.fetch_and(~((uint64_t{0xff} << 24) | (uint64_t{1} << 32)), std::memory_order_release);
  }

  void RefuseFailure(XessProxyFailure failure, bool device_lost) {
    Refuse(XessProxyFailureReason(failure, device_lost));
  }

  void Refuse(XessFgReason reason) {
    uint64_t value = value_.load(std::memory_order_relaxed);
    constexpr uint64_t kRunning = uint64_t{1} << 32;
    do {
      const auto current = XessFgReason(value & 0xff);
      const bool retain = reason != XessFgReason::kDeviceLost && current != XessFgReason::kUnknown &&
                          current != XessFgReason::kProbing && current != XessFgReason::kReady;
      uint64_t next = (value & ~(kRunning | uint64_t{0xff})) | uint64_t(retain ? current : reason);
      if (reason == XessFgReason::kDeviceLost) {
        next = (next & ~(uint64_t{0xff} << 40)) | uint64_t(reason) << 40;
      }
      if (value_.compare_exchange_weak(value, next, std::memory_order_release,
                                       std::memory_order_relaxed)) return;
    } while (true);
  }

 private:
  std::atomic<uint64_t> value_{0};
};

}  // namespace mcla::gpu

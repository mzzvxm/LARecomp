#pragma once

#include <atomic>
#include <cstdint>

namespace mcla::gpu {

// Probe the driver only when a process exit can leave the device for OS cleanup.
template <typename ProbeDeviceLoss>
constexpr bool ShouldSkipDeviceTeardown(bool enabled, bool fast_exit, bool diagnostics,
                                        ProbeDeviceLoss probe_device_loss) {
  return enabled && fast_exit && !diagnostics && !probe_device_loss();
}

// Predict teardown when the device is created, using the exit settings and assuming a healthy device.
constexpr bool ReleasesDeviceAtExit(bool skip_enabled, bool fast_exit, bool diagnostics) {
  return !ShouldSkipDeviceTeardown(skip_enabled, fast_exit, diagnostics, [] { return false; });
}

enum class DeviceTeardown { kOrderly, kCheckFastExitWork, kRetainLostDevice };

constexpr DeviceTeardown PlanDeviceTeardown(bool device_lost, bool skip_enabled, bool fast_exit,
                                            bool diagnostics) {
  if (device_lost) return DeviceTeardown::kRetainLostDevice;
  return ReleasesDeviceAtExit(skip_enabled, fast_exit, diagnostics)
             ? DeviceTeardown::kOrderly : DeviceTeardown::kCheckFastExitWork;
}

// Close and build admission use the same atomic word. Once Close sees zero
// active builds, nobody can enter a driver compile while shutdown joins them.
class PipelineBuildGate {
 public:
  class Attempt {
   public:
    explicit Attempt(PipelineBuildGate& gate) {
      uint32_t state = gate.state_.load();
      while (!(state & kClosed)) {
        if (gate.state_.compare_exchange_weak(state, state + 1)) {
          gate_ = &gate;
          break;
        }
      }
    }
    ~Attempt() {
      if (gate_) gate_->state_.fetch_sub(1);
    }
    Attempt(const Attempt&) = delete;
    Attempt& operator=(const Attempt&) = delete;
    explicit operator bool() const { return gate_ != nullptr; }

   private:
    PipelineBuildGate* gate_ = nullptr;
  };

  uint32_t Close() { return state_.fetch_or(kClosed) & ~kClosed; }
  bool Closed() const { return (state_.load() & kClosed) != 0; }

 private:
  static constexpr uint32_t kClosed = uint32_t{1} << 31;
  std::atomic<uint32_t> state_{0};
};

}  // namespace mcla::gpu

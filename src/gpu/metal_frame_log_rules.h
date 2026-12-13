#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace mcla::gpu::metal_frame_log {

inline bool DisplayHitch(std::optional<double> gap_ms) {
  return gap_ms && std::isfinite(*gap_ms) && *gap_ms > 50.0;
}

// The caller serializes updates: completion and presentation callbacks can
// arrive in either order, including after the render thread has moved on.
class Frame {
 public:
  bool AddCommand() {
    if (closed_) return false;
    ++pending_;
    ++commands_;
    return true;
  }
  void CommandFinished(double begin, double end) {
    if (!pending_) return;
    --pending_;
    if (!std::isfinite(begin) || !std::isfinite(end) || begin <= 0 || end <= begin) valid_gpu_ = false;
    else gpu_ms_ += (end - begin) * 1000.0;
  }
  void CloseCommands() { closed_ = true; }
  void FinishCpu(double milliseconds) { cpu_ms_ = milliseconds; }
  bool Ready() const { return closed_ && !pending_ && cpu_ms_.has_value(); }
  std::optional<double> GpuMs() const {
    return Ready() && commands_ && valid_gpu_ ? std::optional(gpu_ms_) : std::nullopt;
  }
  std::optional<double> CpuMs() const { return cpu_ms_; }

 private:
  uint32_t pending_ = 0;
  uint32_t commands_ = 0;
  bool closed_ = false;
  bool valid_gpu_ = true;
  double gpu_ms_ = 0;
  std::optional<double> cpu_ms_;
};

struct Present {
  double displayed = 0;
  bool reported = false;

  bool Ready(const Frame& frame) const {
    return std::isfinite(displayed) && displayed > 0 && frame.Ready() && !reported;
  }
};

// A late callback cannot establish the gap to the preceding displayed frame.
class DisplayCadence {
 public:
  std::optional<double> Observe(double seconds) {
    if (!std::isfinite(seconds) || seconds <= 0 || seconds <= previous_) return {};
    const double gap = previous_ > 0 ? (seconds - previous_) * 1000.0 : 0;
    previous_ = seconds;
    return gap;
  }
 private:
  double previous_ = 0;
};

// PresentMon's DisplayedTime is how long this frame stayed on screen, not
// the absolute timestamp supplied by Metal's presented callback.
inline std::optional<double> DisplayDuration(double shown, double next) {
  if (!std::isfinite(shown) || !std::isfinite(next) || shown <= 0 || next <= shown) return {};
  return (next - shown) * 1000.0;
}

// Hold a bounded number of callbacks to allow GPU and display notifications
// arriving out of order to be written in display order.
template <typename T>
class DisplayOrder {
 public:
  explicit DisplayOrder(size_t capacity = 128) : capacity_(capacity) {}
  void Push(T row) { pending_.push_back(std::move(row)); }
  bool Ready() const { return pending_.size() > capacity_; }
  bool Empty() const { return pending_.empty(); }
  T PopOldest() {
    const auto it = std::min_element(pending_.begin(), pending_.end(),
        [](const T& a, const T& b) { return a.displayed < b.displayed; });
    T result = std::move(*it);
    pending_.erase(it);
    return result;
  }
  template <typename Emit>
  void Drain(Emit emit) {
    while (!Empty()) emit(PopOldest());
  }
 private:
  size_t capacity_;
  std::vector<T> pending_;
};

}  // namespace mcla::gpu::metal_frame_log

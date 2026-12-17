#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace mcla::gpu::metal_compile_counts {

enum class Kind : size_t { kShader, kGraphics, kCompute, kCount };
using Counts = std::array<uint64_t, size_t(Kind::kCount)>;

// Creations can finish on worker threads. Snapshots count completions, so their
// differences belong to the interval in which the work finished.
class Counter {
 public:
  void Completed(Kind kind) {
    counts_[size_t(kind)].fetch_add(1, std::memory_order_relaxed);
  }

  Counts Read() const {
    Counts result{};
    for (size_t i = 0; i < result.size(); ++i) {
      result[i] = counts_[i].load(std::memory_order_relaxed);
    }
    return result;
  }

 private:
  std::array<std::atomic<uint64_t>, size_t(Kind::kCount)> counts_{};
};

inline Counts Difference(const Counts& newer, const Counts& older) {
  Counts result{};
  for (size_t i = 0; i < result.size(); ++i) result[i] = newer[i] - older[i];
  return result;
}

// Only advance when a frame was actually written. Snapshots from late or
// generated presentations must not move a cumulative counter backwards.
class FrameRecorder {
 public:
  template <typename Store>
  void Frame(const Counts& total, Store store) {
    Counts current{};
    for (size_t i = 0; i < current.size(); ++i) {
      current[i] = total[i] > previous_[i] ? total[i] : previous_[i];
    }
    if (store(Difference(current, previous_))) previous_ = current;
  }

  template <typename Log>
  void Finish(const Counts& total, Log log) const { log(total); }

 private:
  Counts previous_{};
};

inline Counter session;
inline FrameRecorder frame_recorder;

}  // namespace mcla::gpu::metal_compile_counts

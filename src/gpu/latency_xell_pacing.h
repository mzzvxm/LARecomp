#pragma once

#include <cstdint>

namespace mcla::gpu::latency {

struct XellMode {
  bool enabled = false;
  uint32_t interval_us = 0;
  uint64_t output_revision = 0;

  bool operator==(const XellMode&) const = default;
};

constexpr XellMode StandaloneXellMode(bool eligible, bool enabled, bool fixed_step,
                                     bool generated, int32_t fps_limit) {
  if (!eligible || !enabled || fixed_step || generated) return {};
  // Round up so that the resulting frame rate does not exceed the requested cap.
  const auto cap = fps_limit > 0 ? static_cast<uint32_t>(fps_limit) : 0;
  return {true, cap ? (1'000'000u + cap - 1) / cap : 0};
}

// Render-thread state. Readers on other threads use the renderer's published owner.
class XellPacing {
 public:
  enum class Result { kUnchanged, kDraining, kSettled, kRefused };

  bool OwnsPacing() const { return applied_.enabled; }

  // Begin retires the old deadline and closes admission to the current XeLL context.
  // Drained must cover both in-flight SDK calls and outstanding GPU work. A failed
  // SetSleepMode leaves the context's mode unknown, so discard it before restoring
  // ordinary pacing. The caller can reopen marker admission once this settles.
  template <typename Begin, typename Drained, typename Apply, typename Discard>
  Result Update(XellMode want, Begin begin, Drained drained, Apply apply, Discard discard) {
    if (want != requested_) {
      requested_ = want;
      refused_ = false;
    }
    if (refused_ || (!draining_ && want == applied_)) return Result::kUnchanged;
    if (!draining_) {
      begin();
      draining_ = true;
    }
    if (!drained()) return Result::kDraining;
    draining_ = false;
    if (want != applied_ && !apply(want)) {
      discard();
      applied_ = {};
      refused_ = true;
      return Result::kRefused;
    }
    applied_ = want;
    return Result::kSettled;
  }

 private:
  XellMode requested_;
  XellMode applied_;
  bool draining_ = false;
  bool refused_ = false;
};

}  // namespace mcla::gpu::latency

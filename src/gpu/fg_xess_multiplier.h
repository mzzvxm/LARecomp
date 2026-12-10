#pragma once

#include <algorithm>
#include <cstdint>

namespace mcla::gpu {

// One instance belongs to one initialized proxy and is used on its owner thread.
class XessFgMultiplier {
 public:
  enum class Result { kApplied, kUnchanged, kUnavailable, kFailed };

  // Both limits count interpolated frames. The initialized limit includes any
  // driver override and must be queried again for every new proxy.
  void SetLimits(uint32_t device_limit, uint32_t initialized_limit) {
    const uint32_t limit = std::min({device_limit, initialized_limit, 3u});
    maximum_ = limit ? limit + 1 : 0;
    requested_ = 2;
    applied_ = 0;
    failed_ = false;
    RequestReset();
  }

  template <typename SetCount>
  Result Apply(int requested, bool device_lost, SetCount set_count) {
    requested_ = static_cast<uint32_t>(std::clamp(requested, 2, 4));
    if (device_lost || failed_) { failed_ = true; return Result::kFailed; }
    if (!maximum_) return Result::kUnavailable;
    const auto next = std::min(requested_, maximum_);
    if (next == applied_) return Result::kUnchanged;
    if (!set_count(next - 1)) { failed_ = true; return Result::kFailed; }
    applied_ = next;
    RequestReset();
    return Result::kApplied;
  }

  bool NeedsChange(int requested) const {
    if (!maximum_ || failed_) return false;
    const auto choice = static_cast<uint32_t>(std::clamp(requested, 2, 4));
    return std::min(choice, maximum_) != applied_;
  }

  uint32_t requested() const { return requested_; }
  uint32_t maximum() const { return maximum_; }
  uint32_t applied() const { return applied_; }
  uint32_t effective() const { return failed_ ? 0 : applied_; }
  bool limited() const { return maximum_ && requested_ > maximum_; }
  bool reset_required() const { return reset_; }
  uint64_t reset_token() const { return reset_ ? reset_token_ : 0; }
  void PresentAcknowledged(uint64_t token) { if (token && token == reset_token_) reset_ = false; }

 private:
  uint32_t maximum_ = 0, requested_ = 2, applied_ = 0;
  bool failed_ = false;
  bool reset_ = true;
  uint64_t reset_token_ = 0;
  void RequestReset() { reset_ = true; if (++reset_token_ == 0) ++reset_token_; }
};

template <typename Wait, typename Apply>
bool ApplyXessMultiplierAfterDrain(bool changing, bool pacing_busy, Wait wait, Apply apply) {
  if (changing && pacing_busy) return true;
  if (changing && !wait()) return false;
  return apply();
}

}  // namespace mcla::gpu

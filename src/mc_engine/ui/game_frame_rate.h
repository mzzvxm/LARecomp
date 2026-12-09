#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace mcla::ui::game_frame_rate {

struct Rate {
  double fps = 0;
  double frame_ms = 0;
  bool available = false;
};

// A rolling estimate from cumulative guest swaps sampled at overlay redraws.
class Window {
 public:
  void Reset() { count_ = 0; }

  Rate Observe(double now_ms, uint64_t swaps, double latest_frame_ms) {
    const Sample current{now_ms, swaps};
    if (!count_ || now_ms < last_.ms || swaps < last_.swaps) {
      first_ = 0;
      count_ = 1;
      samples_[0] = last_ = current;
      progress_ms_ = now_ms;
      return {};
    }
    if (swaps > last_.swaps) {
      progress_ms_ = now_ms;
    }
    last_ = current;

    const double cutoff = now_ms - kWindowMs;
    while (count_ > 1 && At(1).ms <= cutoff) {
      first_ = (first_ + 1) % samples_.size();
      --count_;
    }
    if (now_ms - At(count_ - 1).ms >= kSpacingMs) {
      samples_[(first_ + count_) % samples_.size()] = current;
      ++count_;
    }

    // A swap may precede the redraw that sees it, so this is a lower bound on frame age.
    const double age_ms = now_ms - progress_ms_;
    if (age_ms >= kWindowMs) {
      return {0, age_ms, true};
    }

    const Sample& left = At(0);
    double span = now_ms - left.ms;
    double completed = double(swaps - left.swaps);
    if (span <= 0 || completed == 0) {
      return {};
    }
    const double frame_ms = latest_frame_ms > 0 ? latest_frame_ms : span / completed;
    if (left.ms < cutoff) {
      // Only the oldest interval straddles the window. Estimate the fraction of its swaps inside.
      const Sample& right = count_ > 1 ? At(1) : current;
      const double fraction = (right.ms - cutoff) / (right.ms - left.ms);
      completed = double(swaps - right.swaps) + fraction * double(right.swaps - left.swaps);
      span = kWindowMs;
    } else if (span < kWindowMs) {
      // Opening mid-frame can leave a short initial sample. Floor it at the measured frame time.
      span = (std::max)(span, frame_ms);
    }
    return {completed * kWindowMs / span, (std::max)(frame_ms, age_ms), true};
  }

 private:
  struct Sample {
    double ms;
    uint64_t swaps;
  };

  const Sample& At(std::size_t i) const { return samples_[(first_ + i) % samples_.size()]; }

  static constexpr double kWindowMs = 1000;
  static constexpr double kSpacingMs = 10;
  // The retained second and one sample at or before its boundary.
  std::array<Sample, std::size_t(kWindowMs / kSpacingMs) + 2> samples_{};
  std::size_t first_ = 0;
  std::size_t count_ = 0;
  Sample last_{};
  double progress_ms_ = 0;
};

}  // namespace mcla::ui::game_frame_rate

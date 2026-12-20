#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "metal_auto_model.h"

namespace mcla::gpu::metal_auto {

inline constexpr double kFeedbackSettleSeconds = 5.0;
inline constexpr std::size_t kFeedbackFrames = 300;

struct MeasuredGpu {
  double median_ms;
  double p99_ms;
  double maximum_ms;
  double second_worst_ms = maximum_ms;
};

inline bool EligibleFrame(bool scene_and_no_menu, bool has_choice, bool settled,
                          bool upscaled, bool metal, bool play_view, bool chosen_mode) {
  return scene_and_no_menu && has_choice && settled && upscaled && metal && play_view && chosen_mode;
}

// The caller supplies completed gameplay frames in order. A menu, load, or
// change of choice resets the window; no partially filled window decides.
class FeedbackWindow {
 public:
  void Reset() { started_ = false; count_ = 0; complete_ = false; }
  // A gap invalidates a partial window, but must not undo a decision.
  void ResetPending() { if (!complete_) Reset(); }

  std::optional<MeasuredGpu> Observe(double now, bool gameplay, double gpu_ms) {
    if (complete_) return {};
    if (!gameplay || !std::isfinite(now)) { Reset(); return {}; }
    if (started_ && now < since_) Reset();
    if (!started_) { started_ = true; since_ = now; }
    if (now < since_ + kFeedbackSettleSeconds ||
        !std::isfinite(gpu_ms) || gpu_ms <= 0) return {};
    values_[count_++] = gpu_ms;
    if (count_ != values_.size()) return {};
    auto sorted = values_;
    std::sort(sorted.begin(), sorted.end());
    complete_ = true;
    return MeasuredGpu{(sorted[149] + sorted[150]) / 2.0, sorted[296], sorted[299], sorted[298]};
  }

 private:
  std::array<double, kFeedbackFrames> values_{};
  std::size_t count_ = 0;
  double since_ = 0;
  bool started_ = false;
  bool complete_ = false;
};

inline bool StartFeedbackKey(const std::array<uint32_t, 6>& next,
                             std::array<uint32_t, 6>& current, uint64_t& epoch,
                             FeedbackWindow& window, uint64_t& last_frame) {
  if (next == current) return false;
  current = next;
  ++epoch;
  window.Reset();
  last_frame = 0;
  return true;
}

inline bool HoldsTarget(const MeasuredGpu& measured, int fps, double refresh_hz) {
  if ((fps != kFastFps && fps != kSteadyFps) || !std::isfinite(measured.median_ms) ||
      !std::isfinite(measured.p99_ms) || !std::isfinite(measured.second_worst_ms) ||
      measured.median_ms <= 0 || measured.p99_ms <= 0 || measured.second_worst_ms <= 0) return false;
  const double refresh = std::isfinite(refresh_hz) && refresh_hz > 0 ? refresh_hz : 60.0;
  const auto displayed = [refresh](double ms) {
    return std::ceil(ms * refresh / 1000.0 - 1e-9) * 1000.0 / refresh;
  };
  const double budget = 1000.0 / fps + 1e-9;
  // Two frames at or above the limit fail the window; one outlier is tolerated.
  return measured.second_worst_ms < kMaxFrameMs && displayed(measured.median_ms) <= budget &&
      (fps != kFastFps || displayed(measured.p99_ms) <= budget);
}

// A correction can only move to a later supported mode. Reuse the same model
// and preference order after excluding the failed mode and sharper modes.
inline Decision Correction(const Model& model, uint32_t cores, uint32_t generation,
                           uint32_t width, uint32_t height, double refresh,
                           std::array<Candidate, 5> candidates, uint32_t current_mode,
                           int current_fps) {
  const auto original = candidates;
  bool passed_current = false;
  for (auto& candidate : candidates) {
    if (!passed_current) {
      candidate.supported = false;
      if (candidate.mode == current_mode) passed_current = true;
    }
  }
  auto next = Choose(model, cores, generation, width, height, refresh, candidates);
  if (current_fps == kFastFps && (!next.has_supported_mode || next.fps != kFastFps)) {
    // The failed candidate is the 60 fps mode, so it may still run at 30.
    // Modes sharper than the current one remain excluded.
    candidates = original;
    bool reached = false;
    for (auto& candidate : candidates) {
      if (candidate.mode == current_mode) reached = true;
      if (!reached) candidate.supported = false;
    }
    auto slow = Choose(model, cores, generation, width, height, refresh, candidates);
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      if (slow.predictions[i].steady) {
        slow.mode = candidates[i].mode;
        slow.fps = kSteadyFps;
        slow.meets_target = true;
        return slow;
      }
    }
    if (!next.has_supported_mode) {
      slow.fps = kSteadyFps;
      slow.meets_target = false;
      return slow;
    }
  }
  return next;
}

// A failed configuration is corrected at most once per session. Store the
// replacement as well so returning to the same configuration cannot undo it.
class CorrectionHistory {
 public:
  using Key = std::array<uint32_t, 4>;  // output width, height, refresh, supported modes

  std::optional<Decision> Find(const Key& key) const {
    for (const auto& entry : entries_) if (entry.first == key) return entry.second;
    return {};
  }

  bool Record(const Key& key, const Decision& decision) {
    if (Find(key)) return false;
    entries_.emplace_back(key, decision);
    return true;
  }

 private:
  std::vector<std::pair<Key, Decision>> entries_;
};

inline Decision RestoreCorrection(const CorrectionHistory& history,
                                  const CorrectionHistory::Key& key, Decision calculated) {
  if (auto saved = history.Find(key)) return *saved;
  return calculated;
}

struct FeedbackAssessment {
  bool held = false;
  bool attempted = false;
  Decision correction;
};

inline FeedbackAssessment Assess(const MeasuredGpu& measured, const Model& model,
                                 uint32_t cores, uint32_t generation,
                                 const CorrectionHistory::Key& key,
                                 const std::array<Candidate, 5>& candidates,
                                 const Decision& current, CorrectionHistory& history) {
  if (HoldsTarget(measured, current.fps, key[2])) return {true, false, {}};
  if (history.Find(key)) return {};
  const auto next = Correction(model, cores, generation, key[0], key[1], key[2], candidates,
                               current.mode, current.fps);
  history.Record(key, next.has_supported_mode ? next : current);
  return {false, true, next};
}

}  // namespace mcla::gpu::metal_auto

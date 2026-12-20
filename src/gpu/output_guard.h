#pragma once

#include "output_fallback.h"
#include "output_memory.h"
#include "scale.h"

namespace mcla::gpu::output_guard {

// Only Metal has the memory admission check and next-launch failure record.
inline constexpr Scale BackendCeiling(Scale requested, bool metal) {
  return !metal && requested.n > 60 ? Scale{60} : requested;
}

enum class Reason { kWithin4K, kFits, kPreviousFailure, kStateUnavailable, kBudget };

struct Decision {
  uint32_t width = 0;
  uint32_t height = 0;
  Reason reason = Reason::kWithin4K;
  output_memory::Estimate estimate;
  std::error_code error;
  bool capped() const {
    return reason == Reason::kPreviousFailure || reason == Reason::kStateUnavailable ||
           reason == Reason::kBudget;
  }
};

// Before the upscaler has a context, its chosen scene size is not known yet.
// Reserve a full-output scene, so even a later choice of native AA fits.
inline output_memory::Request RequestFor(uint32_t width, uint32_t height, uint32_t msaa,
                                         bool upscaler, bool keep_msaa, bool generation,
                                         uint32_t present_width = 0, uint32_t present_height = 0) {
  return {width, height, width, height, upscaler && !keep_msaa ? 1u : msaa,
          4, upscaler, generation, present_width, present_height};
}

// The caller supplies the settled 16:9 output area on the renderer's grid.
// Existing device allocations count as well as the replacement images.
inline Decision Choose(const output_memory::Request& request, uint64_t used, uint64_t budget,
                       output_fallback::Session& state) {
  Decision decision{request.output_width, request.output_height};
  if (request.output_width <= 3840 && request.output_height <= 2160) return decision;
  decision.estimate = output_memory::EstimateFor(request);
  const auto previous = state.Previous(request.output_width, request.output_height, decision.error);
  if (previous == output_fallback::Match::kYes) decision.reason = Reason::kPreviousFailure;
  else if (previous == output_fallback::Match::kUnavailable) decision.reason = Reason::kStateUnavailable;
  else if (!output_memory::Fits(used, budget, decision.estimate)) decision.reason = Reason::kBudget;
  else decision.reason = Reason::kFits;
  if (decision.capped()) {
    decision.width = 3840;
    decision.height = 2160;
  }
  return decision;
}

}  // namespace mcla::gpu::output_guard

#include "temporal.h"

#if defined(__APPLE__)
#include <rex/logging/log_category.h>

#include "metal_auto_plan.h"

namespace mcla::gpu {

void TemporalSystem::InitializeMetalAutoChoice(Scale output, const uint32_t guest[2]) {
  UpscaleMode mode;
  if (ChooseMetalAuto(output, guest, &mode)) PublishMetalFxStartupSizingMode(mode);
}

bool TemporalSystem::ChooseMetalAuto(Scale output, const uint32_t guest[2], UpscaleMode* mode) {
  if (!metalfx_ || !guest[0] || !guest[1]) return false;
  const auto status = metalfx_->Status();
  if (status.state != BackendState::kAvailable || status.failed) return false;
  const auto target = UpscaleSizeAt(output, {guest[0], guest[1]});
  const uint32_t refresh = metal_auto_refresh_ ? metal_auto_refresh_ : 60;
  const std::array<uint32_t, 6> key{target.width, target.height, guest[0], guest[1],
                                     refresh, status.metalfx_modes};
  if (const auto existing = ExistingMetalAutoChoice(key, mode)) return *existing;
  const auto candidates = metal_auto::Candidates(output, {guest[0], guest[1]},
      status.metalfx_min_scale, status.metalfx_max_scale, status.metalfx_modes);
  auto decision = metal_auto::Choose(metal_auto::kM4Model, metal_auto_hardware_.cores,
      metal_auto_hardware_.generation, target.width, target.height, refresh, candidates);
  const metal_auto::CorrectionHistory::Key history_key{target.width, target.height, refresh,
                                                       status.metalfx_modes};
  decision = RestoreMetalAutoChoice(history_key, decision);
  REXLOG_INFO("[gpu] MetalFX auto: {} (M{}{}, {} GPU cores{}), output {}x{}, refresh {} Hz{}",
              metal_auto_hardware_.name, metal_auto_hardware_.generation,
              MetalAutoGenerationSource(metal_auto_hardware_),
              metal_auto_hardware_.cores, metal_auto_hardware_.assumed_cores ? " assumed" : "",
              target.width, target.height, refresh, metal_auto_refresh_ ? "" : " assumed");
  for (size_t i = 0; i < candidates.size(); ++i) {
    const auto& p = decision.predictions[i];
    REXLOG_INFO("[gpu] MetalFX auto: {} {}x{}: GPU {:.2f} ms, p99 {:.2f} ms, estimated worst {:.2f} ms{}",
                ModeInfoOf(Upscaler::kMetalFx, UpscaleMode(i)).name, candidates[i].scene_width,
                candidates[i].scene_height, p.gpu_ms, p.p99_gpu_ms, p.worst_gpu_ms,
                candidates[i].supported ? "" : "; not supported at this size");
  }
  StageMetalAutoChoice({key, decision, candidates});
  if (!decision.has_supported_mode) {
    REXLOG_WARN("[gpu] MetalFX auto: no mode is supported at this output size");
    return false;
  }
  *mode = UpscaleMode(decision.mode);
  REXLOG_INFO("[gpu] MetalFX auto proposes {} at {} fps{}",
              ModeInfoOf(Upscaler::kMetalFx, *mode).name,
              decision.fps, decision.meets_target ? "" : "; no mode met the estimated budget");
  return true;
}

}  // namespace mcla::gpu
#endif

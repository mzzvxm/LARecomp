#include "temporal.h"
#include "textures.h"

namespace mcla::gpu {

void TemporalSystem::ClearStandIn() {
  if (stand_in_set_ && textures_) {
    textures_->ClearOverride();
  }
  stand_in_set_ = false;
  frame_.upscaled = false;
}

void TemporalSystem::EndFrame() {
  const bool upscaled = frame_.upscaled;
  const Upscaler running = frame_.upscaler;
#if defined(__APPLE__)
  // The stand-in and frame are cleared before the present's feedback is read.
  metal_auto_finished_frame_.epoch = metal_auto_epoch_;
  metal_auto_finished_frame_.key = metal_auto_key_;
  metal_auto_finished_frame_.mode = uint32_t(mode_in_use_);
  metal_auto_finished_frame_.gameplay = metal_auto::EligibleFrame(
      true, metal_auto_has_choice_, !stage_.active, upscaled,
      running == Upscaler::kMetalFx, frame_.view == temporal::View::kPlay,
      mode_in_use_ == metal_auto_choice_);
#endif
  CountPostStandIn();
  ClearStandIn();
  PublishRunningUpscaler(upscaled ? running : Upscaler::kOff);
  if (enabled_) EndActiveFrame(upscaled);
}

#if defined(__APPLE__)
bool TemporalSystem::BeginMetalAutoChoice(const std::array<uint32_t, 6>& key) {
  return metal_auto::StartFeedbackKey(key, metal_auto_key_, metal_auto_epoch_,
                                      metal_auto_window_, metal_auto_last_feedback_);
}

metal_auto::Decision TemporalSystem::RestoreMetalAutoChoice(
    const metal_auto::CorrectionHistory::Key& key, metal_auto::Decision decision) const {
  return metal_auto::RestoreCorrection(metal_auto_corrections_, key, decision);
}

std::optional<metal_auto::MeasuredGpu> TemporalSystem::ObserveMetalAutoSample(
    const metal_frame_log::FeedbackSample& sample) {
  if (!metal_auto_has_choice_ || sample.info.epoch != metal_auto_epoch_ ||
      sample.info.key != metal_auto_key_ || sample.info.mode != uint32_t(metal_auto_choice_)) return {};
  if (metal_auto_last_feedback_ && sample.info.frame <= metal_auto_last_feedback_) return {};
  if (metal_auto_last_feedback_ && sample.info.frame != metal_auto_last_feedback_ + 1)
    metal_auto_window_.ResetPending();
  metal_auto_last_feedback_ = sample.info.frame;
  return metal_auto_window_.Observe(sample.info.submitted_seconds, sample.info.gameplay, sample.gpu_ms);
}

metal_frame_log::FeedbackInfo TemporalSystem::MetalAutoFeedback(uint64_t frame, bool gameplay) const {
  auto info = metal_auto_finished_frame_;
  info.frame = frame;
  info.gameplay = info.gameplay && gameplay;
  info.submitted_seconds = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
  return info;
}
#endif

}  // namespace mcla::gpu

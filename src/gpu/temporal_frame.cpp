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
      true, metal_auto_has_choice_, true, upscaled,
      running == Upscaler::kMetalFx, frame_.view == temporal::View::kPlay,
      mode_in_use_ == metal_auto_choice_);
#endif
  CountPostStandIn();
  ClearStandIn();
  PublishRunningUpscaler(upscaled ? running : Upscaler::kOff);
  trigger_samples_ = 0;
  if (enabled_) EndActiveFrame(upscaled);
}

#if defined(__APPLE__)
void TemporalSystem::StageMetalAutoChoice(const MetalAutoCandidate& candidate) {
  metal_auto_candidate_ = candidate;
}

void TemporalSystem::QueueMetalAutoCorrection(const metal_auto::Decision& correction) {
  metal_auto_correction_candidate_ = MetalAutoCandidate{metal_auto_key_, correction,
                                                        metal_auto_candidates_};
}

bool TemporalSystem::PrioritizeMetalAutoCorrection() {
  if (!metal_auto_correction_candidate_) return false;
  const auto candidate = *metal_auto_correction_candidate_;
  if (candidate.key != metal_auto_key_ || !metal_auto_has_choice_) {
    metal_auto_correction_candidate_.reset();
    return false;
  }
  StageMetalAutoChoice(candidate);
  return true;
}

std::optional<bool> TemporalSystem::ExistingMetalAutoChoice(
    const std::array<uint32_t, 6>& key, UpscaleMode* mode) {
  if (metal_auto_candidate_ && metal_auto_candidate_->key == key) {
    const auto& pending = metal_auto_candidate_->decision;
    if (pending.has_supported_mode) *mode = UpscaleMode(pending.mode);
    return pending.has_supported_mode;
  }
  if (key == metal_auto_key_) {
    metal_auto_candidate_.reset();
    if (metal_auto_has_choice_) *mode = metal_auto_choice_;
    return metal_auto_has_choice_;
  }
  return {};
}

bool TemporalSystem::FinishMetalAutoChoice(bool targets_ready, bool backend_ready) {
  if (!metal_auto_candidate_) return false;
  const auto candidate = *metal_auto_candidate_;
  metal_auto_candidate_.reset();
  if (metal_auto_correction_candidate_ && metal_auto_correction_candidate_->key == candidate.key)
    metal_auto_correction_candidate_.reset();
  if (!targets_ready || !backend_ready || !candidate.decision.has_supported_mode) return false;
  BeginMetalAutoChoice(candidate.key);
  metal_auto_decision_ = candidate.decision;
  metal_auto_candidates_ = candidate.candidates;
  metal_auto_choice_ = UpscaleMode(candidate.decision.mode);
  metal_auto_has_choice_ = true;
  PublishMetalFxAutoMode(metal_auto_choice_);
  PublishMetalFxAutoFps(candidate.decision.fps);
  return true;
}

bool TemporalSystem::RetargetMetalAuto(
    const std::function<bool(const std::function<bool()>&)>& commit,
    const std::function<bool()>& targets, bool& attempted, bool& ready) {
  const bool committed = commit([&] {
    attempted = true;
    return ready = targets();
  });
  FinishMetalAutoChoice(ready, committed);
  return committed;
}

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

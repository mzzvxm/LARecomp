#include "temporal.h"
#include "textures.h"

#include <cstdio>

namespace mcla::gpu {

// The frame boundary uses the production EndFrame, ClearStandIn and feedback
// methods. No GPU resources exist in this host test.
void TemporalSystem::CountPostStandIn() {}
void TemporalSystem::EndActiveFrame(bool) {}
void TextureCache::ClearOverride() {}
TemporalMotion::~TemporalMotion() = default;
UpscalerMasks::~UpscalerMasks() = default;
void PublishRunningUpscaler(Upscaler) {}

struct MetalAutoFrameTest {
  static bool Run() {
    TemporalSystem temporal;
    temporal.frame_.upscaled = true;
    temporal.frame_.upscaler = Upscaler::kMetalFx;
    temporal.frame_.view = temporal::View::kPlay;
    temporal.metal_auto_has_choice_ = true;
    temporal.mode_in_use_ = temporal.metal_auto_choice_;
    temporal.metal_auto_epoch_ = 7;
    temporal.metal_auto_key_[0] = 3840;
    const auto frame_mode = temporal.mode_in_use_;
    temporal.EndFrame();
    // The next path can change before feedback is attached to the present.
    temporal.frame_.upscaler = Upscaler::kOff;
    temporal.frame_.view = temporal::View::kPause;
    temporal.stage_.active = true;
    temporal.metal_auto_epoch_ = 8;
    temporal.metal_auto_key_[0] = 2560;
    const auto feedback = temporal.MetalAutoFeedback(41, true);
    if (temporal.frame_.upscaled || !feedback.gameplay || feedback.frame != 41 ||
        feedback.epoch != 7 || feedback.key[0] != 3840 || feedback.mode != uint32_t(frame_mode)) return false;
    if (temporal.MetalAutoFeedback(42, false).gameplay) return false;
    temporal.frame_.upscaled = true;
    temporal.frame_.view = temporal::View::kPause;
    temporal.EndFrame();
    if (temporal.MetalAutoFeedback(43, true).gameplay) return false;

    const std::array<uint32_t, 6> key{2560, 1440, 1280, 720, 120, 15};
    if (!temporal.BeginMetalAutoChoice(key) || temporal.BeginMetalAutoChoice(key) ||
        temporal.metal_auto_key_ != key || temporal.metal_auto_last_feedback_ != 0) return false;
    metal_auto::Decision saved;
    saved.mode = 3;
    saved.fps = 30;
    metal_auto::Decision fresh;
    fresh.mode = 1;
    fresh.fps = 60;
    const metal_auto::CorrectionHistory::Key history_key{2560, 1440, 120, 15};
    if (!temporal.metal_auto_corrections_.Record(history_key, saved) ||
        temporal.RestoreMetalAutoChoice(history_key, fresh).mode != 3 ||
        temporal.RestoreMetalAutoChoice({2560, 1440, 60, 15}, fresh).mode != 1) return false;

    metal_frame_log::FeedbackSample sample{};
    sample.info.epoch = temporal.metal_auto_epoch_;
    sample.info.key = key;
    sample.info.mode = uint32_t(temporal.metal_auto_choice_);
    sample.info.gameplay = true;
    sample.gpu_ms = 20;
    auto observe = [&](uint64_t frame, double time) {
      sample.info.frame = frame;
      sample.info.submitted_seconds = time;
      return temporal.ObserveMetalAutoSample(sample);
    };
    if (observe(1, 0) || observe(2, 6) || observe(4, 6.2)) return false;
    for (size_t i = 0; i < metal_auto::kFeedbackFrames - 1; ++i)
      if (observe(5 + i, 11.2 + double(i) / 60)) return false;
    return observe(304, 17).has_value();
  }
};
}  // namespace mcla::gpu

int main() {
  if (!mcla::gpu::MetalAutoFrameTest::Run()) {
    std::puts("FAIL: finished MetalFX frame feedback");
    return 1;
  }
  std::puts("PASS: finished MetalFX frame feedback");
  return 0;
}

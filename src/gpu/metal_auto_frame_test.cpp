#include "temporal.h"
#include "device.h"
#include "edram.h"
#include "frame.h"
#include "host_passes.h"
#include "pass_timing.h"
#include "resolve.h"
#include "settings/larecomp_settings.h"
#include "textures.h"
#include "upscale_modes.h"
#include "vulkan_pipeline_cache.h"

#include <cstdio>

namespace mcla::gpu {

// The frame boundary uses the production EndFrame, ClearStandIn and feedback
// methods. No GPU resources exist in this host test.
void TemporalSystem::CountPostStandIn() {}
void TemporalSystem::EndActiveFrame(bool) {}
void TextureCache::ClearOverride() {}
TemporalMotion::~TemporalMotion() = default;
void TemporalMotion::Initialize(HostPasses&, PassTiming&) {}
void DecodePool::Stop() {}
HostPrecache::~HostPrecache() = default;
UpscalerMasks::~UpscalerMasks() = default;
Device::Device() = default;
Device::~Device() = default;
FrameRing::~FrameRing() = default;
HostPasses::~HostPasses() = default;
PassTiming::~PassTiming() = default;
TextureCache::~TextureCache() = default;
ResolveCache::~ResolveCache() = default;
EdramTargets::~EdramTargets() = default;
void TemporalSystem::UpdateXeSSProbe() {}
bool TemporalSystem::GuestFrameSize(uint32_t out[2], bool) const {
  out[0] = 1280;
  out[1] = 720;
  return true;
}
std::unique_ptr<TemporalBackend> MakeFfxBackend() { return {}; }
std::unique_ptr<TemporalBackend> MakeDlssBackend() { return {}; }
MetalAutoHardware ReadMetalAutoHardware(plume::RenderDevice*) { return {}; }
uint32_t WindowsBuildNumber() { return 0; }
namespace rayregen {
void NoteDevice(uint32_t, bool, std::string_view, uint32_t) {}
}
void PublishRunningUpscaler(Upscaler) {}
int auto_publications = 0;
UpscaleMode startup_sizing = UpscaleMode::kNativeAa;
void PublishMetalFxStartupSizingMode(UpscaleMode mode) { startup_sizing = mode; }
void PublishMetalFxAutoMode(UpscaleMode) { ++auto_publications; }
void PublishMetalFxAutoFps(int) { ++auto_publications; }
void PublishMetalFxAvailability(bool, bool, uint32_t) {}
const ModeInfo& ModeInfoOf(Upscaler upscaler, UpscaleMode mode) {
  return upscale_modes::InfoOf(upscaler, mode);
}

class StartupBackend final : public TemporalBackend {
 public:
  const char* Name() const override { return "test"; }
  void Probe(Device&, FrameRing&) override {}
  BackendStatus Status() const override {
    BackendStatus status;
    status.state = BackendState::kAvailable;
    status.metalfx_modes = 31;
    status.metalfx_min_scale = 1;
    status.metalfx_max_scale = 3;
    return status;
  }
  void Request(const BackendRequest&) override {}
  bool Ready(const BackendRequest&) const override { return false; }
  void Prepare(const BackendRequest&) override {}
  bool PreparedReady(const BackendRequest&) const override { return true; }
  bool Commit(const BackendRequest&) override { return true; }
  bool CommitWithTargets(const BackendRequest&, const std::function<bool()>& targets) override {
    if (!targets()) return false;
    if (auto_publications) return false;
    committed = true;
    return true;
  }
  void CancelPrepared() override {}
  void Release() override {}
  void Shutdown() override {}
  void Fail(const std::string&) override {}
  bool Upscale(plume::RenderCommandList*, const TemporalInputs&) override { return false; }
  bool committed = false;
};

std::unique_ptr<TemporalBackend> MakeMetalBackend(Device&) {
  return std::make_unique<StartupBackend>();
}

// Only the description is read during initialization. No graphics API calls
// are needed for this lifecycle test.
class StartupDevice final : public plume::RenderDevice {
 public:
  std::unique_ptr<plume::RenderDescriptorSet> createDescriptorSet(const plume::RenderDescriptorSetDesc&) override { return {}; }
  std::unique_ptr<plume::RenderShader> createShader(const void*, uint64_t, const char*, plume::RenderShaderFormat) override { return {}; }
  std::unique_ptr<plume::RenderSampler> createSampler(const plume::RenderSamplerDesc&) override { return {}; }
  std::unique_ptr<plume::RenderPipeline> createComputePipeline(const plume::RenderComputePipelineDesc&) override { return {}; }
  std::unique_ptr<plume::RenderPipeline> createGraphicsPipeline(const plume::RenderGraphicsPipelineDesc&) override { return {}; }
  std::unique_ptr<plume::RenderPipeline> createRaytracingPipeline(const plume::RenderRaytracingPipelineDesc&, const plume::RenderPipeline*) override { return {}; }
  std::unique_ptr<plume::RenderCommandQueue> createCommandQueue(plume::RenderCommandListType) override { return {}; }
  std::unique_ptr<plume::RenderBuffer> createBuffer(const plume::RenderBufferDesc&) override { return {}; }
  std::unique_ptr<plume::RenderTexture> createTexture(const plume::RenderTextureDesc&) override { return {}; }
  std::unique_ptr<plume::RenderAccelerationStructure> createAccelerationStructure(const plume::RenderAccelerationStructureDesc&) override { return {}; }
  std::unique_ptr<plume::RenderPool> createPool(const plume::RenderPoolDesc&) override { return {}; }
  std::unique_ptr<plume::RenderPipelineLayout> createPipelineLayout(const plume::RenderPipelineLayoutDesc&) override { return {}; }
  std::unique_ptr<plume::RenderCommandFence> createCommandFence() override { return {}; }
  std::unique_ptr<plume::RenderCommandSemaphore> createCommandSemaphore() override { return {}; }
  std::unique_ptr<plume::RenderFramebuffer> createFramebuffer(const plume::RenderFramebufferDesc&) override { return {}; }
  std::unique_ptr<plume::RenderQueryPool> createQueryPool(uint32_t, plume::RenderQueryType) override { return {}; }
  void setBottomLevelASBuildInfo(plume::RenderBottomLevelASBuildInfo&, const plume::RenderBottomLevelASMesh*, uint32_t, bool, bool, bool) override {}
  void setTopLevelASBuildInfo(plume::RenderTopLevelASBuildInfo&, const plume::RenderTopLevelASInstance*, uint32_t, bool, bool) override {}
  void setShaderBindingTableInfo(plume::RenderShaderBindingTableInfo&, const plume::RenderShaderBindingGroups&, const plume::RenderPipeline*, plume::RenderDescriptorSet**, uint32_t) override {}
  const plume::RenderDeviceCapabilities& getCapabilities() const override { return capabilities_; }
  const plume::RenderDeviceDescription& getDescription() const override { return description_; }
  plume::RenderSampleCounts getSampleCountsSupported(plume::RenderFormat) const override { return {}; }
  bool beginCapture() override { return false; }
  bool endCapture() override { return false; }
 private:
  plume::RenderDeviceCapabilities capabilities_{};
  plume::RenderDeviceDescription description_{};
};

struct MetalAutoFrameTest {
  static bool InitializeEntry() {
    using namespace larecomp::settings;
    if (!mcla_gpu_upscaler.SetText(rex::SettingLayer::kFile, "metalfx") ||
        !mcla_gpu_metalfx_mode.SetText(rex::SettingLayer::kFile, "auto")) return false;
    Device device;
    device.device_ = std::make_unique<StartupDevice>();
    FrameRing frames;
    HostPasses passes;
    PassTiming timing;
    TextureCache textures;
    ResolveCache resolve;
    EdramTargets edram;
    TemporalSystem startup;
    startup.metal_auto_refresh_ = 240;
    auto_publications = 0;
    startup.Initialize(device, frames, passes, timing, textures, resolve, edram);
    if (!startup.metal_auto_candidate_ || startup.metal_auto_has_choice_ || auto_publications) {
      std::puts("FAIL: real Initialize did not stage its choice without publishing it");
      return false;
    }
    bool attempted = false, ready = false;
    BackendRequest request;
    auto commit = [&](const std::function<bool()>& targets) {
      return startup.metalfx_->CommitWithTargets(request, targets);
    };
    if (startup.RetargetMetalAuto(commit, [] { return false; }, attempted, ready) ||
        auto_publications || startup.metal_auto_has_choice_) return false;
    startup.InitializeMetalAutoChoice(edram.resolution_scale(), std::array<uint32_t, 2>{1280, 720}.data());
    attempted = ready = false;
    if (!startup.RetargetMetalAuto(commit, [] { return true; }, attempted, ready) ||
        !startup.metal_auto_has_choice_ || auto_publications != 2) return false;
    return true;
  }

  static bool Run() {
    if (!InitializeEntry()) return false;
    // Drive the same initial choice and target/backend transaction as the
    // renderer: scene sizing may use the proposal, but the public choice and
    // frame limit must not change until both commits have succeeded.
    TemporalSystem startup;
    startup.metalfx_ = std::make_unique<StartupBackend>();
    startup.metal_auto_refresh_ = 240;
    const uint32_t guest[2] = {1280, 720};
    startup_sizing = UpscaleMode::kNativeAa;
    auto_publications = 0;
    startup.InitializeMetalAutoChoice(Scale{40}, guest);
    if (!startup.metal_auto_candidate_ || startup.metal_auto_has_choice_ ||
        startup_sizing != UpscaleMode::kQuality || auto_publications) {
      std::puts("FAIL: startup published the running Auto choice before its commit");
      return false;
    }
    bool startup_attempted = false, startup_ready = false;
    BackendRequest startup_request;
    auto startup_commit = [&](const std::function<bool()>& targets) {
      return startup.metalfx_->CommitWithTargets(startup_request, targets);
    };
    if (startup.RetargetMetalAuto(startup_commit, [] { return false; },
                                  startup_attempted, startup_ready) ||
        !startup_attempted || startup_ready || startup.metal_auto_has_choice_ ||
        auto_publications) return false;
    startup.InitializeMetalAutoChoice(Scale{40}, guest);
    startup_attempted = startup_ready = false;
    if (!startup.RetargetMetalAuto(startup_commit, [] { return true; },
                                   startup_attempted, startup_ready) ||
        !startup_attempted || !startup_ready || !startup.metal_auto_has_choice_ ||
        startup.metal_auto_choice_ != UpscaleMode::kQuality ||
        !static_cast<StartupBackend*>(startup.metalfx_.get())->committed || auto_publications != 2)
      return false;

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
    if (!observe(304, 17).has_value()) return false;

    TemporalSystem resize;
    resize.metal_auto_key_ = {3840, 2160, 1280, 720, 240, 31};
    resize.metal_auto_has_choice_ = true;
    resize.metal_auto_choice_ = UpscaleMode::kPerformance;
    resize.metal_auto_epoch_ = 5;
    metal_frame_log::FeedbackSample old_sample{};
    old_sample.info.key = resize.metal_auto_key_;
    old_sample.info.epoch = 5;
    old_sample.info.mode = uint32_t(resize.metal_auto_choice_);
    old_sample.info.gameplay = true;
    old_sample.gpu_ms = 20;
    old_sample.info.frame = 1;
    if (resize.ObserveMetalAutoSample(old_sample)) return false;
    for (uint64_t frame = 2; frame <= 300; ++frame) {
      old_sample.info.frame = frame;
      old_sample.info.submitted_seconds = 6 + double(frame) / 60;
      if (resize.ObserveMetalAutoSample(old_sample)) return false;
    }
    TemporalSystem::MetalAutoCandidate candidate{};
    candidate.key = {2560, 1440, 1280, 720, 240, 31};
    candidate.decision.has_supported_mode = true;
    candidate.decision.mode = uint32_t(UpscaleMode::kQuality);
    candidate.decision.fps = 30;
    auto_publications = 0;
    resize.StageMetalAutoChoice(candidate);
    if (resize.metal_auto_key_[0] != 3840 || resize.metal_auto_epoch_ != 5 ||
        resize.metal_auto_last_feedback_ != 300 || auto_publications != 0) return false;
    bool attempted = false, ready = false;
    auto commit = [](const std::function<bool()>& targets) { return targets(); };
    if (resize.RetargetMetalAuto(commit, [] { return false; }, attempted, ready) ||
        !attempted || ready || resize.metal_auto_candidate_ ||
        resize.metal_auto_key_[0] != 3840 || resize.metal_auto_epoch_ != 5 ||
        resize.metal_auto_last_feedback_ != 300 || auto_publications != 0) return false;
    old_sample.info.frame = 301;
    old_sample.info.submitted_seconds = 12;
    if (!resize.ObserveMetalAutoSample(old_sample)) return false;
    resize.StageMetalAutoChoice(candidate);
    attempted = ready = false;
    if (resize.RetargetMetalAuto([](const std::function<bool()>&) { return false; },
                                [] { return true; }, attempted, ready) || attempted || ready ||
        resize.metal_auto_candidate_ ||
        resize.metal_auto_key_[0] != 3840 || auto_publications != 0) return false;
    resize.StageMetalAutoChoice(candidate);
    resize.frame_.upscaled = true;
    resize.frame_.upscaler = Upscaler::kMetalFx;
    resize.frame_.view = temporal::View::kPlay;
    resize.mode_in_use_ = resize.metal_auto_choice_;
    resize.stage_.active = true;
    resize.EndFrame();
    if (!resize.MetalAutoFeedback(302, true).gameplay) return false;
    attempted = ready = false;
    if (!resize.RetargetMetalAuto(commit, [] { return true; }, attempted, ready) ||
        !attempted || !ready || resize.metal_auto_candidate_ ||
        resize.metal_auto_key_[0] != 2560 || resize.metal_auto_epoch_ != 6 ||
        resize.metal_auto_last_feedback_ != 0 || auto_publications != 2) return false;

    // A measured correction can arrive while a different output is being
    // prepared. It belongs to the running output until its own switch commits.
    TemporalSystem corrected;
    corrected.metal_auto_key_ = {3840, 2160, 1280, 720, 240, 31};
    corrected.metal_auto_has_choice_ = true;
    corrected.metal_auto_choice_ = UpscaleMode::kPerformance;
    corrected.metal_auto_decision_.mode = uint32_t(UpscaleMode::kPerformance);
    corrected.metal_auto_decision_.fps = 60;
    corrected.metal_auto_epoch_ = 9;
    corrected.StageMetalAutoChoice(candidate);  // 1440p resize in progress
    auto_publications = 0;
    metal_auto::Decision correction{};
    correction.has_supported_mode = true;
    correction.mode = uint32_t(UpscaleMode::kUltraPerformance);
    correction.fps = 30;
    corrected.QueueMetalAutoCorrection(correction);
    if (auto_publications || corrected.metal_auto_choice_ != UpscaleMode::kPerformance ||
        corrected.metal_auto_decision_.fps != 60 || corrected.metal_auto_key_[0] != 3840)
      return false;
    UpscaleMode pending_mode = UpscaleMode::kNativeAa;
    if (!corrected.PrioritizeMetalAutoCorrection() ||
        !corrected.PrioritizeMetalAutoCorrection() ||
        corrected.ExistingMetalAutoChoice(corrected.metal_auto_key_, &pending_mode) != true ||
        pending_mode != UpscaleMode::kUltraPerformance || auto_publications) return false;
    attempted = ready = false;
    if (corrected.RetargetMetalAuto(commit, [] { return false; }, attempted, ready) ||
        corrected.metal_auto_correction_candidate_ || corrected.metal_auto_candidate_ ||
        corrected.metal_auto_choice_ != UpscaleMode::kPerformance ||
        corrected.metal_auto_decision_.fps != 60 || auto_publications) return false;
    corrected.QueueMetalAutoCorrection(correction);
    if (!corrected.PrioritizeMetalAutoCorrection()) return false;
    attempted = ready = false;
    if (!corrected.RetargetMetalAuto(commit, [] { return true; }, attempted, ready) ||
        corrected.metal_auto_correction_candidate_ || corrected.metal_auto_key_[0] != 3840 ||
        corrected.metal_auto_epoch_ != 9 || corrected.metal_auto_choice_ != UpscaleMode::kUltraPerformance ||
        corrected.metal_auto_decision_.fps != 30 || auto_publications != 2) return false;
    corrected.QueueMetalAutoCorrection(correction);
    corrected.metal_auto_key_[0] = 2560;
    if (corrected.PrioritizeMetalAutoCorrection() || corrected.metal_auto_correction_candidate_)
      return false;
    return true;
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

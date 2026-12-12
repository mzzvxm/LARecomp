#include "nrd_occlusion_live.h"

#include <cstdlib>
#include <string_view>

#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

#include "backend.h"
#include "device.h"
#include "nrd_bounce_live.h"
#include "nrd_component.h"
#include "nrd_location.h"
#include "rtao_rules.h"

namespace mcla::gpu {
using Layout = plume::RenderTextureLayout;
namespace Stage = plume::RenderBarrierStage;
constexpr auto kStorage = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;

struct NrdOcclusionPass::Api {
  NrdOcclusionDispatchApi dispatch;
  NrdOcclusionShaderExport shader = nullptr;
};
struct NrdOcclusionPass::State {
  State(Device& device, std::shared_ptr<const Api> component)
      : guides(device, denoiser_capture::BounceGuidePass::Mode::kWorldAo), api(std::move(component)) {}
  ~State() { if (instance) api->dispatch.destroy(instance); }
  denoiser_capture::BounceGuidePass guides;
  std::shared_ptr<const Api> api;
  void* instance = nullptr;
  plume::RenderDescriptorSetBuilder bindings;
  std::unique_ptr<plume::RenderPipelineLayout> layout;
  std::unique_ptr<plume::RenderPipeline> pipeline;
};

NrdOcclusionPass::NrdOcclusionPass(Device& device, FrameRing& frames, HostPasses& passes)
    : device_(device), frames_(frames), passes_(passes) {
#ifdef LARECOMP_NRD_PLUME_ABI
  const auto location = NrdLocation::Find(rex::platform::GetExecutablePath(),
                                          std::getenv("LARECOMP_NRD_DIRECTORY"),
                                          std::getenv("LARECOMP_NRD_TOOLCHAIN_KEY"));
  if (!location || !SupportsNrdPackedGuide(*device.device())) return;
  std::string error;
  api_ = NrdModule::Open<Api>(location->directory, location->key, [](const NrdModule& module, Api& api, std::string& reason) {
    const auto load = reinterpret_cast<NrdOcclusionDispatchExport>(module.Resolve("LarecompNrdOcclusionDispatchV1"));
    const auto* table = load ? load() : nullptr;
    api.shader = reinterpret_cast<NrdOcclusionShaderExport>(module.Resolve("LarecompNrdOcclusionShaderV1"));
    if (!table || !table->plume_abi || std::string_view(table->plume_abi) != LARECOMP_NRD_PLUME_ABI ||
        !table->create || !table->destroy || !table->record || !table->submitted || !table->release || !api.shader) {
      reason = "occlusion dispatcher or Plume ABI mismatch";
      return false;
    }
    api.dispatch = *table;
    return true;
  }, error);
  if (!api_) REXLOG_WARN("[denoiser] world AO NRD unavailable ({})", error);
#endif
}
NrdOcclusionPass::~NrdOcclusionPass() { Release(); }

const HostImage* NrdOcclusionPass::Previous(uint32_t width, uint32_t height, float reach) const {
  return rtao::KeepNrdOutput(output_valid_, output_.width == width && output_.height == height, reach_ == reach)
      ? &output_ : nullptr;
}

void NrdOcclusionPass::Release() {
  frames_.Retire(std::move(state_));
  passes_.ReleaseImage(input_);
  passes_.ReleaseImage(output_);
  submitted_ = false;
  output_valid_ = false;
}
void NrdOcclusionPass::FinishRecording() {
  if (!recording_ || *work_ == FrameWorkStatus::kRecording) return;
  submitted_ = *work_ != FrameWorkStatus::kDiscarded;
  if (submitted_) api_->dispatch.submitted(recording_.get());
  if (submitted_) output_valid_ = true;
  if (!submitted_) frames_.Retire(std::move(state_));
  if (submitted_) REXLOG_DEBUG("[denoiser] world-ao frame {} NRD submitted", previous_frame_);
  recording_.reset();
  work_.reset();
}

bool NrdOcclusionPass::Prepare(uint32_t width, uint32_t height, float reach, bool& start_failed) {
  start_failed = false;
  FinishRecording();
  if (recording_) return false;
  return rtao::PrepareNrd(bool(api_), width, height, reach, start_failed, [&] {
    if (state_ && input_.width == width && input_.height == height && reach_ == reach) return true;
    const bool keep_output = rtao::KeepNrdOutput(output_valid_, input_.width == width && input_.height == height,
                                                 reach_ == reach);
    if (keep_output) frames_.Retire(std::move(state_));
    else Release();
    const bool spirv = ActiveBackend() == Backend::kVulkan;
    auto next = std::make_unique<State>(device_, api_);
    const NrdBounceConfig config{uint16_t(width), uint16_t(height), spirv, false, {reach * 1024.0f, 0.0f, 1.0f}};
    next->instance = api_->dispatch.create(*device_.device(), config);
    if (!next->instance) return false;
    next->bindings.begin();
    next->bindings.addTexture(0);
    next->bindings.addReadWriteTexture(1);
    next->bindings.end();
    plume::RenderPipelineLayoutBuilder layout;
    layout.begin(false, false);
    layout.addDescriptorSet(next->bindings);
    layout.addPushConstant(0, 1, sizeof(float), plume::RenderShaderStageFlag::COMPUTE);
    layout.end();
    next->layout = device_.CreatePipelineLayout(layout, "world AO NRD pack layout");
    uint32_t bytes = 0;
    const void* code = api_->shader(spirv, &bytes);
    const auto shader = code && bytes ? device_.CreateShader(code, bytes, "Pack", "world AO NRD pack") : nullptr;
    if (!next->layout || !shader) return false;
    next->pipeline = device_.CreateComputePipeline({next->layout.get(), shader.get(), 8, 8, 1}, "world AO NRD pack");
    if (!next->pipeline || !passes_.EnsureImage(input_, width, height, plume::RenderFormat::R16_FLOAT, "world AO NRD input", kStorage) ||
        !passes_.EnsureImage(output_, width, height, plume::RenderFormat::R16_FLOAT, "world AO NRD output", kStorage)) return false;
    reach_ = reach;
    state_ = std::move(next);
    return true;
  });
}

const HostImage* NrdOcclusionPass::Record(plume::RenderCommandList& list, const HostImage& distance,
    const HostImage& depth, const HostImage& normal, const denoiser_capture::BounceGuidePass::WorldAoInputs& inputs,
    const denoiser_capture::GuideView& camera, uint64_t frame, bool reset) {
  if (!state_) return nullptr;
  auto work = frames_.TrackWork();
  auto set = device_.CreateDescriptorSet(state_->bindings, 2, 0, "world AO NRD pack set");
  if (!work || !set) return nullptr;
  const bool continuing = submitted_ && previous_frame_ + 1 == frame && !reset;
  const auto& before = continuing ? previous_ : camera;
  if (!state_->guides.Record(list, frames_, {camera, before}, depth, normal, &inputs)) return nullptr;
  const plume::RenderTextureBarrier barriers[] = {{distance.texture.get(), Layout::SHADER_READ},
                                                    {input_.texture.get(), Layout::GENERAL}};
  list.barriers(Stage::COMPUTE, barriers, 2);
  set->setTexture(0, distance.texture.get(), Layout::SHADER_READ, distance.view.get());
  set->setTexture(1, input_.texture.get(), Layout::GENERAL, input_.view.get());
  list.setComputePipelineLayout(state_->layout.get());
  list.setComputeDescriptorSet(set.get(), 0);
  list.setComputePushConstants(0, &reach_, 0, sizeof(reach_));
  list.setPipeline(state_->pipeline.get());
  list.dispatch((input_.width + 7) / 8, (input_.height + 7) / 8, 1);
  frames_.Retire(std::move(set));
  const auto plane = [](const HostImage& image) { return NrdBounceImage{image.texture.get(), image.view.get()}; };
  const auto& guides = state_->guides.images();
  const NrdBounceImage planes[]{plane(guides[0]), plane(guides[1]), plane(guides[2]), plane(input_), plane(output_)};
  const NrdBounceFrame settings{camera.camera.view_to_clip.data(), camera.camera.world_to_view.data(),
      before.camera.view_to_clip.data(), before.camera.world_to_view.data(), camera.camera.jitter->data(),
      before.camera.jitter->data(), uint16_t(input_.width), uint16_t(input_.height), uint32_t(frame), 0.0f,
      continuing ? NrdBounceHistory::kContinue : NrdBounceHistory::kClearAndRestart};
  void* recorded = api_->dispatch.record(state_->instance, list, settings, planes);
  if (!recorded) { submitted_ = false; return nullptr; }
  recording_ = std::shared_ptr<void>(recorded, [api = api_](void* ptr) { api->dispatch.release(ptr); });
  frames_.RetireAction([keep = recording_] {});
  work_ = std::move(work);
  previous_ = camera;
  previous_frame_ = frame;
  list.barriers(Stage::GRAPHICS_AND_COMPUTE, plume::RenderTextureBarrier(output_.texture.get(), Layout::SHADER_READ));
  output_.layout = Layout::SHADER_READ;
  return &output_;
}
}  // namespace mcla::gpu

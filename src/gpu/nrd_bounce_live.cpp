#include "nrd_bounce_live.h"

#include <algorithm>
#include <cstdlib>

#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

#include "backend.h"
#include "descriptors.h"
#include "device.h"
#include "frame.h"
#include "gi_pixel_rules.h"
#include "nrd_component.h"
#include "nrd_location.h"

#if defined(LARECOMP_GPU_HAS_D3D12)
#include <plume_d3d12.h>
#endif
#if defined(LARECOMP_GPU_HAS_VULKAN)
#include <plume_vulkan.h>
#endif

namespace mcla::gpu {
namespace {
namespace history = denoiser_history;
using Format = plume::RenderFormat;
using Layout = plume::RenderTextureLayout;
namespace Stage = plume::RenderBarrierStage;
constexpr auto kStorage = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
constexpr auto kFormat = Format::R16G16B16A16_FLOAT;
constexpr NrdBounceConfig kConfig{0, 0, false, true, {3.0f, 0.1f, 20.0f}};

struct Push {
  uint32_t sizes[4], slots[4], steps[4];
  float hit[4], lin[4], right[4], up[4], forward[4];
};
static_assert(sizeof(Push) == 128);
}  // namespace

#ifdef LARECOMP_NRD_PLUME_ABI
bool SupportsNrdPackedGuide(plume::RenderDevice& device) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    auto* native = static_cast<plume::D3D12Device&>(device).d3d;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R10G10B10A2_UNORM};
    return SUCCEEDED(native->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
           (support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) &&
           (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE);
  }
#endif
#if defined(LARECOMP_GPU_HAS_VULKAN)
  VkFormatProperties support{};
  vkGetPhysicalDeviceFormatProperties(static_cast<plume::VulkanDevice&>(device).physicalDevice,
                                      VK_FORMAT_A2B10G10R10_UNORM_PACK32, &support);
  return (support.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
#else
  return false;
#endif
}
#endif

struct BounceNrdPass::Api {
  NrdBounceDispatchApi dispatch;
  NrdBounceShaderExport shader;
};

struct BounceNrdPass::State {
  State(Device& device, std::shared_ptr<const Api> component)
      : guides(device, denoiser_capture::BounceGuidePass::Mode::kBounce), api(std::move(component)) {}
  ~State() { if (dispatcher) api->dispatch.destroy(dispatcher); }
  denoiser_capture::BounceGuidePass guides;
  std::shared_ptr<const Api> api;
  void* dispatcher = nullptr;
  uint32_t width = 0, height = 0;
  std::array<HostImage, 4> coefficients;
  plume::RenderDescriptorSetBuilder bindings;
  std::array<uint32_t, 7> slots{};
  std::unique_ptr<plume::RenderPipelineLayout> layout;
  std::array<std::unique_ptr<plume::RenderPipeline>, 3> pipeline;
};

struct BounceNrdPass::Recording {
  ~Recording() { if (frame) api->dispatch.release(frame); }
  std::shared_ptr<const Api> api;
  void* frame = nullptr;
  FrameWork work;
  history::Decision decision;
};

BounceNrdPass::BounceNrdPass(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes)
    : device_(device), frames_(frames), heap_(heap), passes_(passes) {
#ifdef LARECOMP_NRD_PLUME_ABI
  const auto location = NrdLocation::Find(rex::platform::GetExecutablePath(),
                                          std::getenv("LARECOMP_NRD_DIRECTORY"),
                                          std::getenv("LARECOMP_NRD_TOOLCHAIN_KEY"));
  if (!location || !SupportsNrdPackedGuide(*device.device())) return;
  std::string error;
  api_ = NrdModule::Open<Api>(location->directory, location->key, [](const NrdModule& module, Api& api, std::string& reason) {
    auto get = reinterpret_cast<NrdBounceDispatchExport>(module.Resolve("LarecompNrdBounceDispatchV1"));
    auto* table = get ? get() : nullptr;
    api.shader = reinterpret_cast<NrdBounceShaderExport>(module.Resolve("LarecompNrdBounceShaderV2"));
    if (!table || !table->plume_abi || std::string_view(table->plume_abi) != LARECOMP_NRD_PLUME_ABI ||
        !table->create || !table->destroy || !table->record || !table->submitted || !table->release || !api.shader) {
      reason = "bounce dispatcher or Plume ABI mismatch";
      return false;
    }
    api.dispatch = *table;
    return true;
  }, error);
  if (!api_) REXLOG_WARN("[denoiser] bounce NRD unavailable ({})", error);
#endif
}

BounceNrdPass::~BounceNrdPass() { Release(); }

void BounceNrdPass::Release() {
  frames_.Retire(std::move(state_));
  passes_.ReleaseImage(resolved_);
}

void BounceNrdPass::FinishRecording() {
  if (!recording_ || *recording_->work == FrameWorkStatus::kRecording) return;
  const bool discarded = *recording_->work == FrameWorkStatus::kDiscarded;
  if (recording_->frame) {
    if (!discarded) api_->dispatch.submitted(recording_->frame);
    (void)stream_.Complete(recording_->decision,
                           discarded ? history::Completion::kDiscarded : history::Completion::kSubmitted);
  }
  recording_.reset();
  if (discarded) Release();
}

bool BounceNrdPass::Prepare(uint32_t width, uint32_t height) {
  if (state_ && state_->width == width && state_->height == height) return true;
  auto next = std::make_unique<State>(device_, api_);
  auto config = kConfig;
  config.width = uint16_t(width);
  config.height = uint16_t(height);
  config.spirv = ActiveBackend() == Backend::kVulkan;
  next->dispatcher = api_->dispatch.create(*device_.device(), config);
  if (!next->dispatcher) return false;
  next->width = width;
  next->height = height;
  for (auto& image : next->coefficients) {
    image.texture = device_.CreateTexture(plume::RenderTextureDesc::Texture2D(width, height, 1, kFormat, kStorage), "bounce REBLUR coefficient");
    if (!image.texture) return false;
    image.view = device_.CreateTextureView(*image.texture, plume::RenderTextureViewDesc::Texture2D(kFormat), "bounce REBLUR coefficient");
    if (!image.view) return false;
  }
  next->bindings.begin();
  for (uint32_t i = 0; i < 5; ++i) next->slots[i] = next->bindings.addTexture(i);
  for (uint32_t i = 5; i < 7; ++i) next->slots[i] = next->bindings.addReadWriteTexture(i);
  next->bindings.end();
  plume::RenderPipelineLayoutBuilder builder;
  builder.begin(false, false);
  builder.addDescriptorSet(heap_.texture_set_builder());
  builder.addDescriptorSet(next->bindings);
  builder.addDescriptorSet(heap_.texture_set_builder());
  builder.addPushConstant(0, 3, sizeof(Push), plume::RenderShaderStageFlag::COMPUTE);
  builder.end();
  next->layout = device_.CreatePipelineLayout(builder, "bounce NRD layout");
  if (!next->layout) return false;
  for (uint32_t i = 0; i < next->pipeline.size(); ++i) {
    uint32_t bytes = 0;
    const auto* code = api_->shader(i, config.spirv, &bytes);
    if (!code || !bytes) return false;
    auto shader = device_.CreateShader(code, bytes, i ? "Resolve" : "Pack", "bounce NRD shader");
    if (!shader) return false;
    next->pipeline[i] = device_.CreateComputePipeline({next->layout.get(), shader.get(), 8, 8, 1}, "bounce NRD");
    if (!next->pipeline[i]) return false;
  }
  frames_.Retire(std::move(state_));
  state_ = std::move(next);
  return true;
}

void BounceNrdPass::Dispatch(plume::RenderCommandList& list, const Frame& frame, bool resolve,
                              std::unique_ptr<plume::RenderDescriptorSet> set) {
  auto& state = *state_;
  const auto& c = state.coefficients;
  const HostImage* images[] = {resolve ? &c[2] : &frame.signal, resolve ? &c[3] : &frame.direction,
                               &frame.hit, &frame.depth, &frame.normal, resolve ? &resolved_ : &c[0], &c[1]};
  plume::RenderTextureBarrier barriers[7];
  const uint32_t slots = resolve ? 6 : 7;
  for (uint32_t i = 0; i < slots; ++i) {
    const auto layout = i < 5 ? Layout::SHADER_READ : Layout::GENERAL;
    barriers[i] = {images[i]->texture.get(), layout};
    set->setTexture(state.slots[i], images[i]->texture.get(), layout, images[i]->view.get());
  }
  Push push{{state.width, state.height, frame.render_width, frame.render_height},
            {frame.depth_slot, frame.normal_slot, frame.albedo_slot, frame.ao_slot},
            {frame.stride, frame.stride, 1, frame.sample0},
            {kConfig.hit_distance[0], kConfig.hit_distance[1], kConfig.hit_distance[2], gi_pixel::kReachM}};
  std::copy_n(frame.receiver.lin, 4, push.lin);
  std::copy_n(frame.receiver.right, 3, push.right);
  std::copy_n(frame.receiver.up, 3, push.up);
  std::copy_n(frame.receiver.forward, 3, push.forward);
  list.barriers(Stage::COMPUTE, barriers, slots);
  list.setComputePipelineLayout(state.layout.get());
  list.setComputeDescriptorSet(heap_.texture_set(), 0);
  list.setComputeDescriptorSet(set.get(), 1);
  list.setComputeDescriptorSet(heap_.texture_set(), 2);
  list.setPipeline(state.pipeline[resolve ? gi_pixel::NrdResolveShader(frame.multisampled) : 0].get());
  list.setComputePushConstants(0, &push, 0, sizeof(push));
  list.dispatch(gi_pixel::Groups(resolve ? frame.render_width : state.width),
                gi_pixel::Groups(resolve ? frame.render_height : state.height), 1);
  const plume::RenderTextureBarrier restore[] = {
      {frame.signal.texture.get(), frame.signal.layout}, {frame.direction.texture.get(), frame.direction.layout},
      {frame.hit.texture.get(), frame.hit.layout}, {frame.depth.texture.get(), frame.depth.layout},
      {frame.normal.texture.get(), frame.normal.layout}};
  list.barriers(Stage::COMPUTE, restore + (resolve ? 2 : 0), resolve ? 3 : 5);
  frames_.Retire(std::move(set));
}

const HostImage* BounceNrdPass::Record(plume::RenderCommandList& list, const Frame& frame,
                                       denoiser::StartAttempt* start) {
  if (start) *start = denoiser::StartAttempt::kNone;
  FinishRecording();
  if (!api_ || recording_) return nullptr;
  if (!frame.direction.texture) {
    if (start) *start = denoiser::StartAttempt::kFailed;
    return nullptr;
  }
  const auto& view = frame.view;
  const auto w = view.resource.width, h = view.resource.height;
  const history::Configuration dimensions{uint64_t(ActiveBackend()), 1, uint32_t(frame.multisampled), frame.stride,
                                          {w, h}, {frame.render_width, frame.render_height}};
  auto reset = frame.reset;
  if (!state_) reset |= history::Cause::kFirstUse;
  const auto decision = stream_.Prepare({frame.id, dimensions, history::Availability::kUsable, false, reset});
  if (decision.mode == history::Mode::kSkip) return nullptr;
  const auto failed = [&]() -> const HostImage* {
    (void)stream_.Complete(decision, history::Completion::kRecordFailed);
    return nullptr;
  };
  if (decision.new_instance) Release();
  if (!Prepare(w, h) || !passes_.EnsureImage(resolved_, frame.render_width, frame.render_height,
                                             kFormat, "bounce SH resolve", kStorage)) {
    if (start) *start = denoiser::StartAttempt::kFailed;
    return failed();
  }
  auto pack = device_.CreateDescriptorSet(state_->bindings, 7, 0, "bounce NRD pack");
  auto resolve = device_.CreateDescriptorSet(state_->bindings, 7, 0, "bounce NRD resolve");
  auto work = frames_.TrackWork();
  if (!pack || !resolve) {
    if (start) *start = denoiser::StartAttempt::kFailed;
    return failed();
  }
  if (!work) return failed();
  const bool continuous = decision.mode == history::Mode::kContinue;
  const auto& previous = continuous ? previous_ : view;
  if (!state_->guides.Record(list, frames_, {view, previous}, frame.depth, frame.normal)) {
    if (start) *start = denoiser::StartAttempt::kFailed;
    return failed();
  }
  if (start) *start = denoiser::StartAttempt::kReady;
  Dispatch(list, frame, false, std::move(pack));
  const auto& guides = state_->guides.images();
  const auto& c = state_->coefficients;
  const auto plane = [](const HostImage& image) { return NrdBounceImage{image.texture.get(), image.view.get()}; };
  const NrdBounceImage planes[] = {plane(guides[0]), plane(guides[1]), plane(guides[2]),
                                  plane(c[0]), plane(c[2]), plane(c[1]), plane(c[3])};
  const auto mode = continuous ? NrdBounceHistory::kContinue
      : decision.mode == history::Mode::kRestart ? NrdBounceHistory::kRestart : NrdBounceHistory::kClearAndRestart;
  const NrdBounceFrame settings{view.camera.view_to_clip.data(), view.camera.world_to_view.data(),
      previous.camera.view_to_clip.data(), previous.camera.world_to_view.data(), view.camera.jitter->data(),
      previous.camera.jitter->data(), uint16_t(w), uint16_t(h), uint32_t(frame.id), 0.0f, mode};
  auto recording = std::make_shared<Recording>();
  recording->api = api_;
  recording->work = std::move(work);
  recording->decision = decision;
  recording->frame = api_->dispatch.record(state_->dispatcher, list, settings, planes);
  recording_ = recording;
  frames_.RetireAction([recording = std::move(recording)] {});
  if (!recording_->frame) return failed();
  Dispatch(list, frame, true, std::move(resolve));
  list.barriers(Stage::GRAPHICS_AND_COMPUTE, plume::RenderTextureBarrier(resolved_.texture.get(), Layout::SHADER_READ));
  resolved_.layout = Layout::SHADER_READ;
  previous_ = view;
  if (!continuous) REXLOG_INFO("[denoiser] bounce NRD {} {}x{} ({})", history::Name(decision.mode), w, h,
                               history::Describe(decision.causes));
  return &resolved_;
}

}  // namespace mcla::gpu

#include "nrd_sigma_live.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <string>
#include <utility>

#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

#include "backend.h"
#include "device.h"
#include "frame.h"
#include "nrd_bounce_live.h"
#include "nrd_component.h"
#include "nrd_location.h"
#include "settings/larecomp_settings.h"

namespace mcla::gpu {
using Format = plume::RenderFormat;
using Layout = plume::RenderTextureLayout;
namespace Stage = plume::RenderBarrierStage;
constexpr auto kStorage = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;

struct NrdSigmaPass::Api {
  NrdSigmaDispatchApi dispatch;
  NrdSigmaShaderExport shader;
  NrdSigmaHistoryFreeRecord history_free = nullptr;
  NrdSigmaFailureExport failure = nullptr;
  NrdSigmaFaultExport fault = nullptr;
};

namespace {
// The causes that made SIGMA decline a frame, once each for the session: the component has no log of its own.
std::mutex g_reasons_mutex;
denoiser::ReasonLog g_reasons;
}  // namespace

struct NrdSigmaPass::State {
  State(Device& device, std::shared_ptr<const Api> component, Mode mode)
      : guides(device, mode == Mode::kSun ? denoiser_capture::BounceGuidePass::Mode::kCitySun
                                         : denoiser_capture::BounceGuidePass::Mode::kBounce), api(std::move(component)) {}
  ~State() { if (instance) api->dispatch.destroy(instance); }
  denoiser_capture::BounceGuidePass guides;
  std::shared_ptr<const Api> api;
  void* instance = nullptr;
  bool fault_on = false;   // the debug fault is armed in the component's instance
  plume::RenderDescriptorSetBuilder bindings;
  std::unique_ptr<plume::RenderPipelineLayout> layout;
  std::array<std::unique_ptr<plume::RenderPipeline>, 2> pipelines;
};

NrdSigmaPass::NrdSigmaPass(Device& device, FrameRing& frames, HostPasses& passes, Mode mode)
    : device_(device), frames_(frames), passes_(passes), mode_(mode) {
#ifdef LARECOMP_NRD_PLUME_ABI
  const auto location = NrdLocation::Find(rex::platform::GetExecutablePath(),
                                          std::getenv("LARECOMP_NRD_DIRECTORY"),
                                          std::getenv("LARECOMP_NRD_TOOLCHAIN_KEY"));
  if (!location || !SupportsNrdPackedGuide(*device.device())) return;
  std::string error;
  api_ = NrdModule::Open<Api>(location->directory, location->key, [mode](const NrdModule& module, Api& api, std::string& reason) {
    const auto load = reinterpret_cast<NrdSigmaDispatchExport>(module.Resolve("LarecompNrdSigmaDispatchV1"));
    const auto* table = load ? load() : nullptr;
    api.shader = reinterpret_cast<NrdSigmaShaderExport>(module.Resolve(
        mode == Mode::kSun ? "LarecompNrdSigmaShaderV3" : "LarecompNrdLocalSigmaShaderV3"));
    api.failure = reinterpret_cast<NrdSigmaFailureExport>(module.Resolve("LarecompNrdSigmaFailureV1"));
    api.fault = reinterpret_cast<NrdSigmaFaultExport>(module.Resolve("LarecompNrdSigmaFaultV1"));
    if (mode == Mode::kLocalHistoryFree) {
      api.history_free = reinterpret_cast<NrdSigmaHistoryFreeRecord>(module.Resolve("LarecompNrdSigmaRecordHistoryFreeV1"));
      if (!api.history_free) {
        reason = "SIGMA history-free dispatcher unavailable";
        return false;
      }
    }
    if (!table || !table->plume_abi || std::string_view(table->plume_abi) != LARECOMP_NRD_PLUME_ABI ||
        !table->create || !table->destroy || !table->record || !table->submitted || !table->release || !api.shader) {
      reason = "SIGMA dispatcher or Plume ABI mismatch";
      return false;
    }
    api.dispatch = *table;
    return true;
  }, error);
  if (!api_) REXLOG_WARN("[denoiser] {} NRD unavailable ({})", mode == Mode::kSun ? "city sun" : "local shadows", error);
#endif
}

NrdSigmaPass::~NrdSigmaPass() { Release(); }

void NrdSigmaPass::Release() {
  frames_.Retire(std::move(state_));
  passes_.ReleaseImage(distance_);
  passes_.ReleaseImage(resolved_);
  passes_.ReleaseImage(penumbra_);
  passes_.ReleaseImage(encoded_);
  submitted_ = false;
}

std::optional<FrameWorkStatus> NrdSigmaPass::FinishRecording() {
  if (!recording_ || *work_ == FrameWorkStatus::kRecording) return std::nullopt;
  const auto status = *work_;
  if (status == FrameWorkStatus::kDiscarded) {
    submitted_ = false;
  } else {
    api_->dispatch.submitted(recording_.get());
    submitted_ = true;
  }
  recording_.reset();
  work_.reset();
  return status;
}

bool NrdSigmaPass::Prepare(uint32_t width, uint32_t height, bool* start_failed) {
  if (start_failed) *start_failed = false;
  FinishRecording();
  if (!api_ || recording_) return false;
  if (state_ && penumbra_.width == width && penumbra_.height == height) return true;
  if (start_failed) *start_failed = true;
  if (width > UINT16_MAX || height > UINT16_MAX) return false;
  Release();
  const bool spirv = ActiveBackend() == Backend::kVulkan;
  auto next = std::make_unique<State>(device_, api_, mode_);
  next->instance = api_->dispatch.create(*device_.device(), uint16_t(width), uint16_t(height), spirv);
  if (!next->instance) return false;
  next->bindings.begin();
  next->bindings.addTexture(0);
  next->bindings.addTexture(1);
  next->bindings.addReadWriteTexture(2);
  if (mode_ != Mode::kSun) {
    next->bindings.addTexture(3);
    next->bindings.addTexture(4);
  }
  next->bindings.end();
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(next->bindings);
  layout.addPushConstant(0, 1, mode_ == Mode::kSun ? 4 : 8, plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  next->layout = device_.CreatePipelineLayout(layout, "SIGMA conversion layout");
  if (!next->layout) return false;
  for (uint32_t pass = 0; pass < 2; ++pass) {
    uint32_t bytes = 0;
    const void* code = api_->shader(pass, spirv, &bytes);
    if (!code || !bytes) return false;
    constexpr const char* sun_entries[]{"Pack", "Resolve"};
    constexpr const char* local_entries[]{"PackLocal", "ResolveLocal"};
    const char* entry = mode_ == Mode::kSun ? sun_entries[pass] : local_entries[pass];
    const auto shader = device_.CreateShader(code, bytes, entry, "SIGMA conversion");
    if (!shader) return false;
    next->pipelines[pass] = device_.CreateComputePipeline({next->layout.get(), shader.get(), 8, 8, 1}, "SIGMA conversion");
    if (!next->pipelines[pass]) return false;
  }
  if (!passes_.EnsureImage(penumbra_, width, height, Format::R16_FLOAT, "city sun penumbra", kStorage) ||
      !passes_.EnsureImage(encoded_, width, height, Format::R8_UNORM, "city sun encoded shadow", kStorage) ||
      (mode_ == Mode::kSun && !passes_.EnsureImage(distance_, width, height, plume::RenderFormat::R16G16B16A16_FLOAT, "city sun blocker distance", kStorage)) ||
      (mode_ != Mode::kLocalHistoryFree &&
       !passes_.EnsureImage(resolved_, width, height, Format::R8G8B8A8_UNORM, "SIGMA resolved visibility", kStorage))) return false;
  state_ = std::move(next);
  if (start_failed) *start_failed = false;
  return true;
}

void NrdSigmaPass::Convert(plume::RenderCommandList& list, plume::RenderDescriptorSet& set, bool resolve,
                           const HostImage& signal, const HostImage& legacy, HostImage& output, float tangent,
                           const LocalShadow* local, const HostImage& depth) {
  const plume::RenderTextureBarrier barriers[] = {{signal.texture.get(), Layout::SHADER_READ},
      {legacy.texture.get(), Layout::SHADER_READ}, {output.texture.get(), Layout::GENERAL}};
  list.barriers(Stage::COMPUTE, barriers, 3);
  set.setTexture(0, signal.texture.get(), Layout::SHADER_READ, signal.view.get());
  set.setTexture(1, legacy.texture.get(), Layout::SHADER_READ, legacy.view.get());
  set.setTexture(2, output.texture.get(), Layout::GENERAL, output.view.get());
  struct { float tangent; uint32_t channel; } push{tangent, local ? local->channel : 0u};
  if (local) {
    if (resolve) {
      const plume::RenderTextureBarrier inputs[] = {{local->hit.texture.get(), Layout::SHADER_READ},
          {depth.texture.get(), Layout::SHADER_READ}};
      list.barriers(Stage::COMPUTE, inputs, 2);
    }
    set.setTexture(3, local->hit.texture.get(), Layout::SHADER_READ, local->hit.view.get());
    set.setTexture(4, depth.texture.get(), Layout::SHADER_READ, depth.view.get());
  }
  list.setComputePipelineLayout(state_->layout.get());
  list.setComputeDescriptorSet(&set, 0);
  list.setComputePushConstants(0, &push, 0, local ? sizeof(push) : sizeof(tangent));
  list.setPipeline(state_->pipelines[resolve].get());
  list.dispatch((output.width + 7) / 8, (output.height + 7) / 8, 1);
  list.barriers(Stage::GRAPHICS_AND_COMPUTE, plume::RenderTextureBarrier(output.texture.get(), Layout::SHADER_READ));
  output.layout = Layout::SHADER_READ;
}

void NrdSigmaPass::ApplyInjectedFault(uint64_t frame) {
  const uint32_t every = uint32_t(std::max<int32_t>(0, larecomp::settings::mcla_gpu_nrd_fault_every.Get()));
  if (!api_->fault || (every == 0 && !state_->fault_on)) return;
  const bool on = denoiser::InjectedNrdFault(frame, every, uint32_t(std::max<int32_t>(1, larecomp::settings::mcla_gpu_nrd_fault_burst.Get())));
  if (on == state_->fault_on) return;
  state_->fault_on = on;
  static std::once_flag said;
  if (on) {
    std::call_once(said, [&] {
      REXLOG_WARN("[denoiser] debug fault injection (mcla_gpu_nrd_fault_every {}, burst {}): the NRD component refuses its descriptor sets on purpose; first on frame {}",
                  every, larecomp::settings::mcla_gpu_nrd_fault_burst.Get(), frame);
    });
  }
  api_->fault(state_->instance, on ? 1u : 0u);
}

void NrdSigmaPass::ReportDeclined(uint64_t frame) const {
  const char* reason = api_->failure ? api_->failure(state_->instance) : nullptr;
  const char* cause = reason ? reason : "the component gave no reason";
  const char* site = mode_ == Mode::kSun ? "city sun" : "local shadows";
  {
    const std::lock_guard lock(g_reasons_mutex);
    if (!g_reasons.First(std::string(site) + ": " + cause)) return;
  }
  REXLOG_WARN("[denoiser] {} NRD SIGMA declined frame {}: {}; the owned filter makes that frame and NRD is asked again, "
              "until three frames in a row decline", site, frame, cause);
}

const HostImage* NrdSigmaPass::Record(plume::RenderCommandList& list, const HostImage& depth,
    const HostImage& legacy, const denoiser_capture::GuideView& camera, const float (&sun)[3],
    float tangent, uint64_t frame, bool reset, const LocalShadow* local, denoiser::StartAttempt* start) {
  if (start) *start = denoiser::StartAttempt::kNone;
  const bool history_free = mode_ == Mode::kLocalHistoryFree;
  if (history_free && (!local || !local->output)) return nullptr;
  HostImage& output = history_free ? *local->output : resolved_;
  auto work = frames_.TrackWork();
  const uint32_t count = local ? 5 : 3;
  auto pack = device_.CreateDescriptorSet(state_->bindings, count, 0, "SIGMA pack set");
  auto resolve = device_.CreateDescriptorSet(state_->bindings, count, 0, "SIGMA resolve set");
  if (!pack || !resolve) {
    if (start) *start = denoiser::StartAttempt::kFailed;
    return nullptr;
  }
  if (!work) return nullptr;
  const bool continuing = !history_free && submitted_ && previous_frame_ + 1 == frame && !reset &&
      previous_tangent_ == tangent && sun[0] * previous_sun_[0] + sun[1] * previous_sun_[1] + sun[2] * previous_sun_[2] > 0.9999f;
  const auto& before = continuing ? previous_ : camera;
  if (!state_->guides.Record(list, frames_, {camera, before}, depth, local ? local->normal : distance_)) {
    if (start) *start = denoiser::StartAttempt::kFailed;
    return nullptr;
  }
  if (start) *start = denoiser::StartAttempt::kReady;
  Convert(list, *pack, false, local ? local->hit : distance_, legacy, penumbra_, tangent, local, depth);
  frames_.Retire(std::move(pack));
  const auto& guides = state_->guides.images();
  const auto plane = [](const HostImage& image) { return NrdBounceImage{image.texture.get(), image.view.get()}; };
  const NrdBounceImage planes[]{plane(guides[0]), plane(guides[1]), plane(guides[2]),
      plane(penumbra_), plane(encoded_)};
  const NrdBounceFrame settings{camera.camera.view_to_clip.data(), camera.camera.world_to_view.data(),
      before.camera.view_to_clip.data(), before.camera.world_to_view.data(), camera.camera.jitter->data(),
      before.camera.jitter->data(), uint16_t(legacy.width), uint16_t(legacy.height), uint32_t(frame), 0.0f,
      continuing ? NrdBounceHistory::kContinue : NrdBounceHistory::kClearAndRestart};
  const auto record = history_free ? api_->history_free : api_->dispatch.record;
  ApplyInjectedFault(frame);
  void* recorded = record(state_->instance, list, settings, sun, planes);
  if (!recorded) {
    if (local) {
      // The light pass still reads the owned image when SIGMA declines this frame.
      list.barriers(Stage::GRAPHICS_AND_COMPUTE,
                    plume::RenderTextureBarrier(legacy.texture.get(), Layout::SHADER_READ));
    }
    submitted_ = false;
    // A declined frame counts against the start latch: three in a row end NRD for the session.
    if (start) *start = denoiser::StartAttempt::kFailed;
    ReportDeclined(frame);
    return nullptr;
  }
  std::shared_ptr<void> keep(recorded, [api = api_](void* ptr) { api->dispatch.release(ptr); });
  if (!history_free) {
    recording_ = keep;
    work_ = std::move(work);
    previous_ = camera;
    previous_sun_ = {sun[0], sun[1], sun[2]};
    previous_tangent_ = tangent;
    previous_frame_ = frame;
  }
  frames_.RetireAction([keep = std::move(keep)] {});
  Convert(list, *resolve, true, encoded_, legacy, output, tangent, local, depth);
  frames_.Retire(std::move(resolve));
  if (local && local->restarted) *local->restarted = !continuing;
  return &output;
}

}  // namespace mcla::gpu

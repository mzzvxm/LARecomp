// MCLA GPU renderer -- the city's ray traced sun shadows. See city_rt_shadow.h.

#include "city_rt_shadow.h"
#include "gfx_preset_apply.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "settings/larecomp_settings.h"
#include "mc_engine/cinematic/capture_visual.h"
#include <rex/logging/log_category.h>

#include "backend.h"
#include "car_rt_scene.h"
#include "city_rt_pane_rules.h"
#include "city_rt_scene.h"
#include "descriptors.h"
#include "denoiser_setting.h"
#include "device.h"
#include "frame.h"
#include "gpu_class.h"
#include "host_precache.h"
#include "host_shaders.h"
#include "hlsl/cabin_shadow_rules.hlsli"
#include "live_text.h"
#include "nrd_sigma_live.h"
#include "nrd_sun_counter.h"
#include "pass_timing.h"
#include "rt_scene_service.h"
#include "temporal_camera.h"
#include "texture_bytes.h"

namespace mcla::gpu {

namespace {

namespace rules = city_rt_shadow;

constexpr const char* kPrefix = "[city rt shadow]";
constexpr const char* kPipelineName = "city rt shadow";
constexpr uint32_t kGroup = 8;  // the shader's thread group is 8 x 8
// The pipeline's place among the occlusion's: the same owner, a variant past the car ray traced pass's 0x100.
constexpr uint32_t kPipelineVariant = 0x101;
// The image goes back after this many frames without the pass (2 s at 60).
constexpr uint32_t kReleaseAfterFrames = 120;
// The check's counters are read back this often (frames).
constexpr uint64_t kReadbackEveryFrames = 120;
// A shadow is never applied beyond this (metres): past it the pixel's depth is too coarse for a ray's origin and the lod is the surface.
constexpr float kMaxRange = 700.0f;
// Under this the pass is not worth a dispatch (nothing is built near the camera yet).
constexpr float kMinRange = 8.0f;
// The occlusion's own gate for rain is the contact march's; the sun's gate is here.
LiveText& Setting() {
  static LiveText text("mcla_gpu_rt_shadows");
  return text;
}
LiveText& AlphaSetting() {
  static LiveText text("mcla_gpu_city_rt_alpha");
  return text;
}

uint64_t PipelineKey() { return HostPrecache::Key(HostPrecache::kAmbientOcclusion, kPipelineVariant); }

// CityRtShadowsAvailable()'s answer: set once the device can trace and the pass's layout and shader exist (Initialize), false again at Shutdown.
std::atomic<bool> g_available{false};

}  // namespace

bool CityRtShadowsAvailable() { return g_available.load(std::memory_order_relaxed); }

CityRtShadow::CityRtShadow() = default;
CityRtShadow::~CityRtShadow() = default;

// ---------------------------------------------------------------------------
// start and end
// ---------------------------------------------------------------------------

void CityRtShadow::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, PassTiming& pass_timing, CarRtScene* car_scene, CityRtScene* city_scene,
                              RtSceneService* service, bool listed_at_start) {
  device_ = &device;
  frames_ = &frames;
  heap_ = &heap;
  passes_ = &passes;
  pass_timing_ = &pass_timing;
  car_scene_ = car_scene;
  city_scene_ = city_scene;
  service_ = service;
  ready_ = false;
  g_available.store(false, std::memory_order_relaxed);
  listed_ = false;
  pipeline_failed_ = false;
  const bool supported = car_scene != nullptr && car_scene->ready() && city_scene != nullptr && city_scene->initialized() && service != nullptr &&
                         CarRtSupported(device.capabilities(), ActiveBackend() == Backend::kVulkan, device.wave_ops());
  if (!supported) {
    passes.precache().Note("ray traced city shadows: not on this graphics card or backend (the game's shadows stand)", 0);
    return;
  }
  if (!MakeLayoutAndShader()) {
    passes.precache().Note("ray traced city shadows: the layout or the shader could not be made (the game's shadows stand)", 0);
    return;
  }
  ready_ = true;
  denoise_.Initialize(device, frames, heap, passes, 7, "city sun", {}, {}, rt_denoise::Format::kRgba8);
  const auto dn_spatial = RtDenoiseV2ShadowShader(false);
  const auto dn_temporal = RtDenoiseV2ShadowShader(true);
  denoise_.InitializeV2({dn_spatial.data, dn_spatial.size, dn_spatial.name}, {dn_temporal.data, dn_temporal.size, dn_temporal.name});
  g_available.store(true, std::memory_order_relaxed);
  if (listed_at_start && city_rt::LevelForRung(gpu_class::Current(), gpu_class::CurrentRtTier(), city_rt::ParseChoice(Setting().Get())) != city_rt::Level::kOff) {
    const uint32_t added = passes.precache().Add(PipelineKey(), kPipelineName, [this] { return MakePipeline(); }) ? 1u : 0u;
    listed_ = true;
    passes.precache().Note("ray traced city shadows: on where the setting says (auto: the High class)", added);
  } else {
    passes.precache().Note("ray traced city shadows: made when first wanted", 0);
  }
}

bool CityRtShadow::MakeLayoutAndShader(bool sigma) {
  if (sigma) {
    sigma_builder_.begin();
    sigma_builder_.addReadWriteTexture(0);
    sigma_builder_.addReadWriteByteAddressBuffer(1);
    sigma_builder_.addReadWriteTexture(2);
    sigma_builder_.end();
  } else {
    output_builder_.begin();
    output_builder_.addReadWriteTexture(0);              // u0: the image the pass writes
    output_builder_.addReadWriteByteAddressBuffer(1);    // u1: the check's counters
    output_builder_.end();
  }

  plume::RenderPipelineLayoutBuilder builder;
  builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
  const uint32_t texture_set = builder.addDescriptorSet(heap_->texture_set_builder());  // space 0: Texture2D<float4>[] (the depth image and the car image)
  const uint32_t output_set = builder.addDescriptorSet(sigma ? sigma_builder_ : output_builder_);  // space 1: the output
  const uint32_t scene_set = builder.addDescriptorSet(car_scene_->SetDesc());           // space 2: the structures (CAR_RT_SPACE)
  builder.addPushConstant(0, kPushSpace, sizeof(Push), plume::RenderShaderStageFlag::COMPUTE);
  builder.end();
  if (texture_set != kTextureSet || output_set != kOutputSet || scene_set != kSceneSet) {
    REXLOG_ERROR("{} the layout's sets are not in the order the shader declares them", kPrefix);
    return false;
  }
  auto& layout = sigma ? sigma_layout_ : layout_;
  layout = device_->CreatePipelineLayout(builder, "city rt shadow layout");
  if (!layout) return false;
  const HostShaderBlob blob = CityRtShadowShader(sigma);
  auto shader = passes_->CreateShader(blob.data, blob.size, blob.name);
  if (!shader) return false;
  if (sigma) {
    sigma_pipeline_ = device_->CreateComputePipeline({layout.get(), shader.get(), kGroup, kGroup, 1}, "city sun blocker trace");
    return bool(sigma_pipeline_);
  }
  shader_ = std::move(shader);
  counters_ = device_->CreateBuffer(plume::RenderBufferDesc::DefaultBuffer(kCounterBytes, plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS),
                                  "city rt shadow check counters");
  for (auto& buffer : readback_) {
    buffer = device_->CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(kCounterBytes), "city rt shadow check readback");
    if (!buffer) return false;
  }
  return bool(counters_);
}

std::unique_ptr<plume::RenderDescriptorSet> CityRtShadow::MakeSigmaSet(const HostImage& output) {
  auto set = device_->CreateDescriptorSet(sigma_builder_, 3, 0, "city sun trace set");
  if (set) {
    const auto& distance = sigma_->distance();
    set->setTexture(0, output.texture.get(), plume::RenderTextureLayout::GENERAL, output.view.get());
    set->setBuffer(1, counters_.get(), kCounterBytes);
    set->setTexture(2, distance.texture.get(), plume::RenderTextureLayout::GENERAL, distance.view.get());
  }
  return set;
}

void CityRtShadow::FinishSigmaRoute() {
  if (sigma_) sigma_->FinishRecording();
  if (!sigma_route_work_ || *sigma_route_work_->work == FrameWorkStatus::kRecording) return;
  using namespace denoiser;
  auto& work = *sigma_route_work_;
  work.outcome.submission = *work.work == FrameWorkStatus::kDiscarded ? Submission::kDropped : Submission::kSubmitted;
  const auto result = Complete(work.plan, work.outcome);
  if (work.capture_update) {
    REXLOG_DEBUG("[denoiser] city-sun sample update {} frame {} wanted {} used {} reason {} guarded {}", *work.capture_update, work.frame,
                 Name(result.wanted), result.used ? Name(*result.used) : "none", Name(result.reason), work.gpu_guard);
  }
  const auto handoff = HistoryChange(sigma_last_route_ ? sigma_last_route_->used : std::nullopt, result);
  if (handoff.restart_owned) denoise_.ResetHistory();
  if (sigma_ && result.used != Route::kNrd && handoff.nrd != denoiser_history::Cause::kNone) {
    sigma_->Release();
  }
  if (!sigma_last_route_ || result.wanted != sigma_last_route_->wanted || result.used != sigma_last_route_->used ||
      result.reason != sigma_last_route_->reason) {
    REXLOG_INFO("[denoiser] city-sun frame {} wanted {} used {} reason {} handoff {}", work.frame,
                Name(result.wanted), result.used ? Name(*result.used) : "none", Name(result.reason), handoff.changed);
  }
  if (result.used) sigma_last_route_ = result;
  sigma_route_work_.reset();
}

void CityRtShadow::Shutdown() {
  FinishSigmaRoute();
  sigma_route_work_.reset();
  sigma_last_route_.reset();
  sigma_start_.Reset();
  denoise_.Shutdown();
  sigma_.reset();
  sigma_pipeline_.reset();
  sigma_layout_.reset();
  if (passes_) {
    passes_->precache().Stop();  // the host builder's function names this object's layout and shader: stop it first
  }
  image_ = HostImage{};
  set_.reset();
  set_texture_ = nullptr;
  counters_.reset();
  for (auto& buffer : readback_) buffer.reset();
  readback_busy_.fill(false);
  pipeline_.reset();
  shader_.reset();
  layout_.reset();
  ready_ = false;
  g_available.store(false, std::memory_order_relaxed);
  wanted_ = false;
  ++generation_;
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  passes_ = nullptr;
  pass_timing_ = nullptr;
  car_scene_ = nullptr;
  city_scene_ = nullptr;
  service_ = nullptr;
}

// ---------------------------------------------------------------------------
// the pipeline
// ---------------------------------------------------------------------------

std::unique_ptr<plume::RenderPipeline> CityRtShadow::MakePipeline() {
  return device_->CreateComputePipeline(plume::RenderComputePipelineDesc(layout_.get(), shader_.get(), kGroup, kGroup, 1), kPipelineName);
}

plume::RenderPipeline* CityRtShadow::Pipeline() {
  if (pipeline_) {
    return pipeline_.get();
  }
  if (pipeline_failed_) {
    return nullptr;
  }
  pipeline_ = passes_->precache().Acquire(PipelineKey(), kPipelineName, [this] { return MakePipeline(); });
  if (!pipeline_) {
    pipeline_failed_ = true;
    REXLOG_ERROR("{} the pass's pipeline could not be made: the game's shadows stand this session", kPrefix);
  }
  return pipeline_.get();
}

bool CityRtShadow::PipelineReady() {
  if (pipeline_) {
    return true;
  }
  if (pipeline_failed_) {
    return false;
  }
  HostPrecache& precache = passes_->precache();
  if (!listed_) {
    std::vector<HostPrecache::Item> fresh;
    fresh.push_back({PipelineKey(), kPipelineName, [this] { return MakePipeline(); }});
    listed_ = true;
    precache.AddLive("ray traced city shadows", std::move(fresh));
    REXLOG_INFO("{} the pass was not listed at the start: the pipeline is made in the background, and the pass runs from the frame it is done", kPrefix);
  }
  return precache.Ready(PipelineKey());
}

// ---------------------------------------------------------------------------
// the frame
// ---------------------------------------------------------------------------

void CityRtShadow::BeginFrame(bool contact_on) {
  FinishSigmaRoute();
  denoise_.OnPresent();
  wanted_ = false;
  level_ = city_rt::Level::kOff;
  if (!ready_ || !city_scene_ || !car_scene_) {
    return;
  }
  // The image goes back once the pass has not run for a while (Record resets the count).
  if (image_.texture && !gfx_preset::retain_scene_resources.load(std::memory_order_relaxed) && ++idle_frames_ >= kReleaseAfterFrames) {
    ReleaseImage();
    idle_frames_ = 0;
  }
  level_ = city_rt::LevelForRung(gpu_class::Current(), gpu_class::CurrentRtTier(), city_rt::ParseChoice(Setting().Get()));  // the tier none (no ray tracing units) runs nothing (rt_tier.h)
  if (level_ == city_rt::Level::kOff || !contact_on) {
    return;  // the contact march is the consumer: without it nothing would read the image (the structures go back by their idle count: the service sees no want)
  }
  // The structures: asked of the scene service, which is the one that tells the city scene its level every frame, so that this pass and the reflections share them. They are
  // built while the pipeline is still being made.
  rt_scene::Needs needs;
  needs.city = level_;
  needs.city_radius = float(larecomp::settings::mcla_gpu_city_rt_radius.Get());
  // the exact cut-out alpha reads the hit data's texture coordinates (the pool) and the cut-outs' textures: asked of the scene service, which makes them where the hit file and
  // the texture file are built and gives them back when nobody asks. Without them the candidates follow the stochastic rule.
  if (rules::ParseAlphaMode(AlphaSetting().Get()) == rules::AlphaMode::kExact) {
    needs.hit = level_;
    needs.textures = TextureScope::kAlpha;
  }
  service_->Want(rt_scene::Consumer::kCitySunShadow, needs);
  if (!PipelineReady()) {
    ++not_ready_;
    return;
  }
  wanted_ = true;
  // The pass wants the cars in the top level too (their shadows on the street): the top level is built only for a frame that asked in the one before, so ask in every frame this is on.
  needs.cars = true;
  service_->Want(rt_scene::Consumer::kCitySunShadow, needs);
}

CityRtShadow::Result CityRtShadow::Record(plume::RenderCommandList* list, const Inputs& in) {
  Result result;
  if (!list || !wanted_ || !ready_ || !car_scene_ || !city_scene_ || !pass_timing_ || !in.depth || !in.depth->texture || in.depth->slot == kNoSlot) {
    return result;
  }
  const CarRtView& view = car_scene_->View();
  const CityRtScene::Stats city = city_scene_->stats();
  // `scene_valid`, not `valid`: the city is in a top level also in a frame the car is not found in (rt_scene_service.h: the predicted camera places it).
  if (!view.scene_valid || !view.set || city.instances == 0) {
    ++no_scene_;
    if (!no_scene_logged_ && (view.scene_valid || city_scene_->pack_ready())) {
      no_scene_logged_ = true;
      REXLOG_INFO("{} no city in the top level at the first frame that wanted it (frame {}: the car's structures {}, the pack {}, {} sectors built so far): the game's shadows stand "
                  "there; counted in the census",
                  kPrefix, in.frame, view.scene_valid ? "exist" : "do not exist (the car is not found, and no camera to place the city by)", city_scene_->pack_ready() ? "is open" : "is not open", city.hi_resident + city.lod_resident);
    }
    return result;
  }
  // The sun: a direction in view space, and above the gate (3 degrees: where the contact shadows' own gate puts the sun's share of the light at nothing).
  const float sun_length = in.to_sun[0] * in.to_sun[0] + in.to_sun[1] * in.to_sun[1] + in.to_sun[2] * in.to_sun[2];
  const float sun_sin = in.to_sun[0] * view.up[0] + in.to_sun[1] * view.up[1] + in.to_sun[2] * view.up[2];
  if (!(sun_length > 0.5f) || sun_sin < rules::kMinSunSin) {
    ++no_sun_;
    return result;
  }
  // How far the answer holds: where the structures are the hi detail the game drew.
  float range = std::min(city_scene_->SafeRange(), kMaxRange);
  const double override_range = larecomp::settings::mcla_gpu_city_rt_range.Get();
  if (override_range > 0.0) {
    range = std::min(range, float(override_range));
  }
  fade_range_ = range;
  if (range < kMinRange) {
    ++no_range_;
    return result;
  }
  plume::RenderPipeline* pipeline = Pipeline();
  if (!pipeline || !EnsureOutput(in.depth->width, in.depth->height)) {
    return result;
  }

  const bool check = larecomp::settings::mcla_gpu_city_rt_check.Get();
  const bool check_view = check && larecomp::settings::mcla_gpu_city_rt_view.Get();
  const rules::AlphaMode alpha = rules::ParseAlphaMode(AlphaSetting().Get());
  const float alpha_reference = rules::ClampAlphaReference(larecomp::settings::mcla_gpu_city_rt_alpha_ref.Get());
  // The exact alpha's picture and counters (the check has its own): the contact shadows' view 7 shows which way the pixel's rays went through the cut-outs.
  const bool alpha_view = !check && alpha == rules::AlphaMode::kExact && larecomp::settings::mcla_gpu_city_rt_alpha_view.Get();
  const bool distance_view = !check && !alpha_view && larecomp::settings::mcla_gpu_city_rt_distance_view.Get();
  using denoiser::Choice;
  using denoiser::NrdResult;
  using denoiser::Route;
  const bool live = !check && !alpha_view && !distance_view;
  const bool wants_sigma = live && denoiser::RequestsNrd(denoiser::ReadOverride().For(denoiser::Site::kCitySun));
  if (wants_sigma && !sigma_) sigma_ = std::make_unique<NrdSigmaPass>(*device_, *frames_, *passes_);
  bool component_ready = wants_sigma && sigma_->available() && !sigma_start_.unavailable();
  auto route = denoiser::Select({.choice = wants_sigma ? Choice::kNrd : Choice::kOwned, .usable = live,
      .has_adapter = wants_sigma, .component_ready = component_ready, .guides_ready = bool(in.camera)});
  const uint32_t readback_slot = frames_->slot();
  std::unique_ptr<plume::RenderDescriptorSet> sigma_set;
  auto start_attempt = denoiser::StartAttempt::kNone;
  if (route.try_nrd_after_vendor) {
    bool start_failed = false;
    const bool prepared = sigma_->Prepare(in.depth->width, in.depth->height, &start_failed);
    const bool trace_ready = prepared && (sigma_pipeline_ || MakeLayoutAndShader(true));
    if (prepared && !trace_ready) start_failed = true;
    if (trace_ready) {
      sigma_set = MakeSigmaSet(image_);
      if (!sigma_set) start_failed = true;
    }
    if (start_failed) start_attempt = denoiser::StartAttempt::kFailed;
  }
  denoiser::Outcome outcome;
  const uint32_t rays = distance_view ? 1u : rules::RaysFor(level_ == city_rt::Level::kUltra, larecomp::settings::mcla_gpu_city_rt_rays.Get());
  const float sun_scale = rules::ClampSunScale(larecomp::settings::mcla_gpu_city_rt_sun.Get());
  // The selected shadow level fixes the maximum ray length. The bounds
  // clip to actual casters when possible, regardless of the streaming budget.
  const auto shadow_budget = city_rt::WithRadius(city_rt::BudgetFor(gpu_class::GpuClass::kHigh, level_),
                                                float(larecomp::settings::mcla_gpu_city_rt_radius.Get()));
  const float ray_length = rules::RayLength(sun_sin, shadow_budget.far_radius);
  const bool have_car = in.car_slot != kNoSlot;

  const bool selective = !check && !alpha_view && !distance_view && larecomp::settings::mcla_gpu_city_rt_shadow_selective.Get();
  Push push = {};
  push.slots[0] = in.depth->slot;
  push.slots[1] = in.depth->width;
  push.slots[2] = in.depth->height;
  push.slots[3] = rules::PackFlags(rays, alpha, have_car, alpha_reference, alpha_view) | (check ? rules::kFlagCheck : 0u) | (check_view ? rules::kFlagView : 0u);
  if (distance_view) {
    push.slots[3] |= rules::kFlagDistanceView;
  }
  if (in.cabin_sun) {
    push.slots[3] |= cabin_shadow::kCabinCityRtFlag;
  }
  const bool vehicle_receivers = larecomp::settings::mcla_gpu_city_rt_car_coverage.Get();
  if (vehicle_receivers) {
    push.slots[3] |= rules::kFlagVehicleReceivers;
  }
  //
  if (selective) {
    push.slots[3] |= rules::kFlagSelective;
    if (view.bounds.Usable()) {
      std::copy(view.bounds.lo.begin(), view.bounds.lo.end(), push.bounds_min);
      std::copy(view.bounds.hi.begin(), view.bounds.hi.end(), push.bounds_max);
      push.slots[3] |= rules::kFlagBounds;
    }
  }
  // The player's cabin behind a window is not traced (hlsl/city_rt_pane.hlsli): where the car's own box is known and the camera is outside the car. A hidden setting turns the rule off, to compare.
  push.slots[3] |= city_rt_pane::FillPush(larecomp::settings::mcla_gpu_city_rt_window_rule.Get(), view.player_frame, push.car_centre, push.car_frame, rules::kFlagPaneBox);
  // A dented car (CarRtScene's structure is undamaged): the box words are needed from inside the car too; the window rule
  // reads them only under its own flag.
  if (in.dent_skip && view.player_frame.valid && view.player_frame.complete) {
    const city_rt_pane::PushWords box = city_rt_pane::Pack(view.player_frame);
    std::memcpy(push.car_centre, box.centre_half_x, sizeof(push.car_centre));
    std::memcpy(push.car_frame, box.words, sizeof(push.car_frame));
    push.slots[3] |= rules::kFlagDentSkip;
  }
  push.noise[0] = in.sun_frame;
  push.noise[1] = city_rt::kMaskCity | car_rt_rules::kMaskBody | car_rt_rules::kMaskTyres | car_rt_rules::kMaskOthers;
  push.noise[2] = uint32_t(in.frame);
  push.noise[3] = have_car ? in.car_slot : 0u;
  push.lens[0] = in.tan_x;
  push.lens[1] = in.tan_y;
  push.lens[2] = ray_length;
  push.lens[3] = range;
  // Where the depth image's pixels sample the picture (the frame's raster shift): the sun trace's positions and the window rule's ray read it on every frame.
  rules::FillSampleShift(in.raster_jitter, in.render_size, in.depth->width, in.depth->height, push.bounds_min[3], push.bounds_max[3]);
  for (int c = 0; c < 3; ++c) {
    push.light[c] = in.to_sun[c] / std::sqrt(sun_length);
  }
  push.light[3] = rules::kSunRadiusTan * sun_scale;

  using Layout = plume::RenderTextureLayout;
  namespace Stage = plume::RenderBarrierStage;
  const auto dispatch = [&](bool sigma) {
    pass_timing_->Mark(list, check ? "city rt check" : sigma ? "city sun blocker trace" : "city rt shadow");
    auto& output = image_;
    // The depth image was left readable by the pixel pass that made it, and the car's image by its compute pass; this compute shader reads them (a layout both can read) and
    // writes the output as a storage image that the pixel passes after it read.
    {
      const plume::RenderTextureBarrier read(in.depth->texture.get(), Layout::SHADER_READ);
      list->barriers(Stage::GRAPHICS_AND_COMPUTE, nullptr, 0, &read, 1);
      const plume::RenderTextureBarrier write(output.texture.get(), Layout::GENERAL);
      list->barriers(Stage::COMPUTE, nullptr, 0, &write, 1);
      if (sigma) list->barriers(Stage::COMPUTE, plume::RenderTextureBarrier(sigma_->distance().texture.get(), Layout::GENERAL));
      output.layout = Layout::GENERAL;
      list->barriers(Stage::COMPUTE, plume::RenderBufferBarrier(counters_.get(), plume::RenderBufferAccess::READ | plume::RenderBufferAccess::WRITE));
    }
    // CHECK: CarRtScene leaves the top level built, and readable by a compute shader, when View().valid (a barrier after its build): the city's structures are built in the same list
    // before it (CityRtScene::Prepare ends with a barrier that makes them readable by the build).
    list->setComputePipelineLayout(sigma ? sigma_layout_.get() : layout_.get());
    list->setComputeDescriptorSet(heap_->texture_set(), kTextureSet);
    list->setComputeDescriptorSet(sigma ? sigma_set.get() : set_.get(), kOutputSet);
    list->setComputeDescriptorSet(view.set, kSceneSet);
    list->setPipeline(sigma ? sigma_pipeline_.get() : pipeline);
    auto args = push;
    if (sigma) {
      args.slots[3] |= rules::kFlagSigmaClear;
      list->setComputePushConstants(0, &args, 0, sizeof(args));
      list->dispatch(1, 1, 1);
      list->barriers(Stage::COMPUTE, plume::RenderBufferBarrier(counters_.get(), plume::RenderBufferAccess::READ | plume::RenderBufferAccess::WRITE));
    }
    args.slots[3] = push.slots[3];
    list->setComputePushConstants(0, &args, 0, sizeof(args));
    list->dispatch((image_.width + kGroup - 1) / kGroup, (image_.height + kGroup - 1) / kGroup, 1);
    {
      const plume::RenderTextureBarrier read(output.texture.get(), Layout::SHADER_READ);
      list->barriers(sigma ? Stage::GRAPHICS_AND_COMPUTE : Stage::GRAPHICS, nullptr, 0, &read, 1);
      output.layout = Layout::SHADER_READ;
    }
  };
  if (sigma_set) dispatch(true);
  const HostImage* sigma_image = nullptr;
  if (sigma_set && route.try_nrd_after_vendor) {
    outcome.nrd = NrdResult::kRecordFailed;
    pass_timing_->Mark(list, "city sun SIGMA");
    const auto& camera = *in.camera;
    const denoiser_capture::Rect rect{0, 0, in.depth->width, in.depth->height};
    denoiser_capture::GuideView guide{{}, {}, rect, rect};
    guide.camera.jitter = std::array{push.bounds_min[3], push.bounds_max[3]};
    for (size_t i = 0; i < 3; ++i) guide.position[i] = float(camera.position[i]);
    // The trace uses positive view Z. Give NRD the matching non-reversed projection.
    for (size_t row = 0; row < 4; ++row) {
      for (size_t column = 0; column < 4; ++column) {
        guide.camera.world_to_view[row * 4 + column] = float((column == 2 ? -1 : 1) * camera.view.m[row][column]);
        const auto& p = camera.projection.m[row];
        guide.camera.view_to_clip[row * 4 + column] = float((row == 2 ? -1 : 1) * (column == 2 ? p[3] - p[2] : p[column]));
      }
    }
    guide.camera.view_to_clip[0] = 1.0f / in.tan_x;
    guide.camera.view_to_clip[5] = 1.0f / in.tan_y;
    float world_sun[3];
    if (SigmaWorldDirection(guide.camera.world_to_view, push.light, world_sun)) {
      const auto handoff = denoiser::HistoryChange(sigma_last_route_ ? sigma_last_route_->used : std::nullopt,
          {route.wanted, Route::kNrd, denoiser::Reason::kNrdAccepted});
      const bool reset = in.camera_cut || handoff.nrd != denoiser_history::Cause::kNone;
      sigma_image = sigma_->Record(*list, *in.depth, image_, guide, world_sun, push.light[3], in.frame, reset,
                                   nullptr, &start_attempt);
    }
    if (sigma_image) {
      outcome.nrd = NrdResult::kRecorded;
    }
  }
  if (sigma_start_.Observe(start_attempt, in.depth->width, in.depth->height)) {
    REXLOG_WARN("[denoiser] city sun NRD unavailable for this session: three consecutive frames in which SIGMA, its trace or its record failed");
    component_ready = false;
    route = denoiser::Select({.choice = Choice::kNrd, .usable = live, .has_adapter = true,
        .component_ready = false, .guides_ready = bool(in.camera)});
  }
  const bool use_owned = rules::UseOwnedSun(bool(sigma_image));
  if (use_owned) dispatch(false);
  outcome.owned = use_owned && live;
  std::optional<uint64_t> update;
  if (wants_sigma || (sigma_last_route_ && sigma_last_route_->wanted == Route::kNrd)) {
    namespace vis = mc::cinematic::capture::visual;
    const auto stamp = vis::CurrentFrameStamp(vis::Bit(vis::kShadowRtSun));
    update = stamp.tagged && (stamp.mask & vis::Bit(vis::kShadowRtSun))
        ? std::optional{stamp.update} : std::nullopt;
    if (auto work = frames_->TrackWork()) {
      sigma_route_work_ = SigmaRouteWork{std::move(work), route, outcome, in.frame, update, false};
    }
  }
  const bool sigma_survey = bool(sigma_set);
  if (sigma_set) frames_->Retire(std::move(sigma_set));
  const bool sample = (check || alpha_view || sigma_survey) &&
                      nrd_sun::SurveyReady(readback_busy_[readback_slot], sigma_survey, in.frame, next_readback_);
  auto readback_work = sample ? frames_->TrackWork() : FrameWork{};
  if (sample && readback_work) {
    list->barriers(plume::RenderBarrierStage::COPY, plume::RenderBufferBarrier(counters_.get(), plume::RenderBufferAccess::READ));
    list->copyBufferRegion(plume::RenderBufferReference(readback_[readback_slot].get(), 0), plume::RenderBufferReference(counters_.get(), 0), kCounterBytes);
    readback_busy_[readback_slot] = true;
    if (!sigma_survey) next_readback_ = in.frame + kReadbackEveryFrames;
    frames_->RetireAction([this, readback_slot, work = std::move(readback_work), frame = in.frame, generation = generation_, width = in.depth->width,
                           height = in.depth->height, instances = city.instances, check, alpha_view, sigma_survey, recorded = bool(sigma_image), update] {
      ProcessReadback(readback_slot, work, frame, generation, width, height, instances, check, alpha_view, sigma_survey, recorded, update);
    });
  } else if (sigma_image) {
    REXLOG_WARN("[denoiser] city-sun nrd frame {} over-bound unknown", in.frame);
    if (update) REXLOG_DEBUG("[denoiser] city-sun guard update {} applied unknown", *update);
  }

  idle_frames_ = 0;
  ++passes_run_;
  rays_estimated_ += uint64_t(in.depth->width) * in.depth->height * (check ? 1u : rays);
  // The check's picture stands in for the shadow only with the view on (the contact shadow view 7 shows it); else the check records no result for the march.
  if (!check || check_view) {
    result.recorded = true;
    result.image = sigma_image ? sigma_image : &image_;
    result.slot = result.image->slot;
    if (!check && vehicle_receivers) result.receiver_range = range;
  }
  const uint32_t state = (rays << 0) | (uint32_t(alpha) << 8) | (uint32_t(level_) << 12) | (check ? 1u << 16 : 0u) | (have_car ? 1u << 17 : 0u) | (alpha_view ? 1u << 18 : 0u) | (selective ? 1u << 19 : 0u) | (rules::PackAlphaReference(alpha_reference) << 20) | (vehicle_receivers ? 1u << 28 : 0u) | (in.cabin_sun ? 1u << 29 : 0u) | (distance_view ? 1u << 30 : 0u);
  if (!check && !alpha_view && !distance_view && !sigma_image && RtDenoise::V2Enabled()) {
    pass_timing_->Mark(list, "city sun denoise");
    if (const HostImage* filtered = denoise_.RecordVisibility(list, image_, *in.depth, in.denoise, in.frame, in.tan_x, in.tan_y, range, state)) {
      result.slot = filtered->slot;
      if (result.recorded) result.image = filtered;
    }
  }
  if (!first_logged_ || state != last_state_) {
    first_logged_ = true;
    last_state_ = state;
    REXLOG_INFO("{} frame {}: image {}x{} (the occlusion's traced size), level {}, {} rays a pixel, sun x{:.1f}, alpha tested triangles {}, applied within {:.0f} m of the camera, rays up to "
                "{:.0f} m, {} instances in the top level ({} hi detail and {} lod sectors), the car's ray traced image {}{} (pass timing label \"city rt shadow\"; mcla_gpu_rt_shadows off compares; "
                "mcla_gpu_contact_shadows_view 7 shows the term, selective rays {})",
                kPrefix, in.frame, in.depth->width, in.depth->height, city_rt::LevelName(level_), rays, sun_scale,
                alpha == rules::AlphaMode::kExclude ? "left out" : alpha == rules::AlphaMode::kOpaque ? "opaque" : alpha == rules::AlphaMode::kExact
                    ? std::format("exact (the texture's alpha against {:.2f}; stochastic where the texture is not resident)", alpha_reference)
                    : std::string("stochastic (half)"),
                range, ray_length, city.instances, city.hi_resident, city.lod_resident, have_car ? "is combined" : "is not there",
                check ? "; THE CHECK IS ON: primary rays against the depth, the sun's rays are not traced"
                      : (alpha_view ? "; THE ALPHA VIEW IS ON: the contact shadows' view 7 shows the cut-outs' path (white none, 0.7 exact, 0.35 stochastic) and the log has the counters" : ""),
                selective ? "on" : "off");
    if (distance_view) {
      REXLOG_INFO("{} nearest accepted sun hit view, sun elevation sine {:.6f}", kPrefix, sun_sin);
    }
  }
  return result;
}

bool CityRtShadow::EnsureOutput(uint32_t width, uint32_t height) {
  constexpr plume::RenderTextureFlags kFlags = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
  const plume::RenderTexture* before = image_.texture.get();
  if (!passes_->EnsureImage(image_, width, height, plume::RenderFormat::R8G8B8A8_UNORM, "city rt shadow image", kFlags)) {
    RetireSet();
    return false;
  }
  if (image_.texture.get() != before) {
    RetireSet();  // a new texture is a new set for it (the old one goes after the lists that name it)
  }
  if (!set_) {
    // Two views: u0 the image and u1 the check's counters (output_builder_). Device::CreateDescriptorSet compares this count with what the backend allocated, and D3D12 allocates one
    // view for each descriptor: the 1 copied from car_rt_ao's one-image set failed this set on D3D12 every frame (the pass never ran); Vulkan does not count.
    // city_rt_shadow_rules_test reads every CreateDescriptorSet call's literal counts against its builder's ranges.
    set_ = device_->CreateDescriptorSet(output_builder_, 2, 0, "city rt shadow output set");
    if (!set_) {
      return false;
    }
    set_->setTexture(0, image_.texture.get(), plume::RenderTextureLayout::GENERAL, image_.view.get());
    set_->setBuffer(1, counters_.get(), kCounterBytes);
    set_texture_ = image_.texture.get();
  }
  if (image_for_[0] != width || image_for_[1] != height) {
    image_for_[0] = width;
    image_for_[1] = height;
    REXLOG_INFO("{} image {}x{} R8G8B8A8_UNORM ({:.1f} MiB), given back after {} frames without the pass", kPrefix, width, height, double(HeldBytes()) / (1024.0 * 1024.0),
                kReleaseAfterFrames);
  }
  return true;
}

void CityRtShadow::RetireSet() {
  if (set_ && frames_) {
    frames_->Retire(std::move(set_));
  }
  set_.reset();
  set_texture_ = nullptr;
}

void CityRtShadow::ReleaseImage() {
  if (!passes_) {
    return;
  }
  passes_->ReleaseImage(image_);
  if (sigma_) sigma_->Release();
  RetireSet();
  image_for_[0] = image_for_[1] = 0;
}

void CityRtShadow::ProcessReadback(uint32_t slot, FrameWork work, uint64_t frame, uint64_t generation, uint32_t width, uint32_t height,
                                   uint32_t instances, bool check, bool alpha_view, bool sigma_survey,
                                   bool sigma_recorded, std::optional<uint64_t> update) {
  readback_busy_[slot] = false;
  if (generation != generation_ || !readback_[slot]) {
    return;
  }
  const void* mapped = FrameWorkCompleted(work) ? readback_[slot]->map() : nullptr;
  if (!mapped) {
    if (sigma_recorded) REXLOG_WARN("[denoiser] city-sun nrd frame {} over-bound unknown", frame);
    else REXLOG_ERROR("{} check of frame {}: the readback could not be mapped", kPrefix, frame);
    if (update && sigma_recorded) REXLOG_DEBUG("[denoiser] city-sun guard update {} applied unknown", *update);
    return;
  }
  uint32_t words[rules::kStatWords];
  std::memcpy(words, mapped, sizeof(words));
  readback_[slot]->unmap();
  if (sigma_survey) {
    if (sigma_recorded) {
      const float excess = std::bit_cast<float>(words[rules::kStatSigmaOverBound]);
      const uint64_t total = nrd_sun::CountOverBound(*sigma_over_bound_count_, excess);
      REXLOG_DEBUG("[denoiser] city-sun nrd frame {} over-bound {} footprint-px {} total {}", frame, excess > 0.0f, excess, total);
      if (update) REXLOG_DEBUG("[denoiser] city-sun guard update {} applied {}", *update,
                               (words[rules::kStatSigmaTrace] & 2u) ? "false" : "unknown");
    }
    return;
  }
  // The counters are never cleared: the interval's words are the difference to the last readback (the first readback has no baseline and says only that it is one).
  if (!have_last_words_) {
    std::memcpy(last_words_, words, sizeof(last_words_));
    have_last_words_ = true;
    REXLOG_INFO("{} check of frame {}: the counters' baseline is taken ({} instances in the top level); the next line is the first with numbers", kPrefix, frame, instances);
    return;
  }
  uint32_t delta[rules::kStatWords];
  rules::CheckDelta(words, last_words_, delta);
  std::memcpy(last_words_, words, sizeof(last_words_));
  if (alpha_view) {
    // The exact alpha's counters (the readback's interval): how the cut-out candidates the rays met were decided. `exact` is the share read from a texture; the rest followed the stochastic rule
    // (no hit data, the texture not resident). `blocked` of the exact ones is the cut-outs' own coverage at the reference.
    const rules::AlphaSummary a = rules::DecodeAlpha(delta);
    if (a.candidates == 0) {
      REXLOG_INFO("{} alpha of frame {}: no cut-out candidate met by a sun ray in the last interval (no fence or grate in the picture's shadows, or the cut-outs are not in the structures)", kPrefix, frame);
    } else {
      REXLOG_INFO("{} alpha of frame {}: {} cut-out candidates over the last interval, {:.1f}% decided by the texture's alpha ({:.1f}% of those blocked the ray, {:.1f}% went through a hole), {} by the "
                  "stochastic rule (no hit data or the texture not resident); mean level {:.2f} from the first resident one, levels 0..7+: {} {} {} {} {} {} {} {}",
                  kPrefix, frame, a.candidates, a.exact_share * 100.0, a.blocked_share * 100.0, (a.exact ? 1.0 - a.blocked_share : 0.0) * 100.0, a.fallback, a.mean_level, a.levels[0], a.levels[1],
                  a.levels[2], a.levels[3], a.levels[4], a.levels[5], a.levels[6], a.levels[7]);
    }
  }
  if (!check) {
    return;
  }
  const rules::CheckSummary s = rules::DecodeCheck(delta);
  if (s.pixels == 0) {
    REXLOG_INFO("{} check of frame {}: no city pixel in the {}x{} depth image in the last interval (the camera sees no city surface, or the sun-less structures are not built)", kPrefix, frame, width, height);
    return;
  }
  // Log coverage, the shares of hits within 1 and 5 percent of the depth image, and the median and 95th-percentile error (the upper edge of the
  // histogram's bin that holds it).
  REXLOG_INFO("{} check of frame {}: {} city pixels over the last interval ({}x{} image, {} instances), {:.1f}% hit a triangle of the city's structures ({} on the hi detail, {} on the lod), "
              "{:.1f}% of the hits are within 1% of the depth image's distance and {:.1f}% within 5%, the error's median is under {:.2f}% and its 95th percentile under {:.2f}%; {} pixels met "
              "nothing",
              kPrefix, frame, s.pixels, width, height, instances, s.coverage * 100.0, s.hi, s.lod, s.within1_share * 100.0, s.within5_share * 100.0, s.p50 * 100.0, s.p95 * 100.0, s.no_hit);
}

uint64_t CityRtShadow::HeldBytes() const {
  return (image_.texture ? TextureBytes(image_.width, image_.height, 1, image_.format) : 0) + denoise_.HeldBytes();
}

std::string CityRtShadow::CensusText() const {
  if (!ready_) {
    return {};
  }
  return std::format("; ray traced city shadows: {} passes since the start, {} frames without the city in the top level, {} without a safe range, {} without the sun, {} waiting for the pipeline",
                     passes_run_, no_scene_, no_range_, no_sun_, not_ready_);
}

}  // namespace mcla::gpu

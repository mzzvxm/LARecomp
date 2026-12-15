// MCLA GPU renderer -- the ray traced visibility of the top K lights. See rt_lights.h; the rules are rt_lights_rules.h, the trace hlsl/rt_lights_trace_cs.hlsl, the reader hlsl/rt_mask_read.hlsli.

#include "rt_lights.h"
#include "gfx_preset_apply.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "backend.h"
#include "car_rt_scene.h"
#include "city_rt_rules.h"
#include "denoiser_setting.h"
#include "descriptors.h"
#include "device.h"
#include "frame.h"
#include "gpu_class.h"
#include "host_precache.h"
#include "host_shaders.h"
#include "lamp_shadows_rules.h"
#include "live_text.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "mc_engine/cinematic/capture_visual.h"
#include "nrd_sigma_live.h"
#include "pass_timing.h"
#include "ray_regen_guides_rules.h"
#include "rt_denoise_v2_rules.h"
#include "rt_scene_service.h"
#include "rt_world_frame.h"
#include "scene_noise.h"
#include "vol_lamp_list.h"

namespace mcla::gpu {

namespace {

namespace rt = larecomp::gpu::rt_lights;
namespace lg = larecomp::gpu;
namespace ll = larecomp::gpu::local_lights;
namespace la = lamp_shadows;
namespace rgd = rayregen::guides;
namespace vis = mc::cinematic::capture::visual;

constexpr const char* kPrefix = "[rt lights]";
constexpr plume::RenderBufferFlags kStorageFlags = plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS;
constexpr plume::RenderTextureFlags kImageFlags = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
// A copy of the game's lamp list this old is not the list any more (the hook is not running, a menu, a day with the hook idle): the lamp shadows' number.
constexpr std::chrono::milliseconds kListMaxAge{500};

using Layout = plume::RenderTextureLayout;
namespace Stage = plume::RenderBarrierStage;

LiveText& ModeSetting() {
  static LiveText text("mcla_gpu_rt_lights");
  return text;
}
LiveText& ShadowsSetting() {
  static LiveText text("mcla_gpu_rt_shadows");
  return text;
}

uint64_t PipelineKey() { return HostPrecache::Key(HostPrecache::kRtLights, 0); }

}  // namespace

RtLights::RtLights() = default;
RtLights::~RtLights() = default;

// ---------------------------------------------------------------------------
// start and end
// ---------------------------------------------------------------------------

void RtLights::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, PassTiming& pass_timing, CarRtScene& car_scene, RtWorldFrame& world, RtSceneService& service) {
  device_ = &device;
  frames_ = &frames;
  heap_ = &heap;
  passes_ = &passes;
  pass_timing_ = &pass_timing;
  car_scene_ = &car_scene;
  world_ = &world;
  service_ = &service;
  ready_ = false;
  pipeline_failed_ = false;
  listed_ = false;
  const bool supported = car_scene.ready() && world.initialized() && CarRtSupported(device.capabilities(), ActiveBackend() == Backend::kVulkan, device.wave_ops());
  if (!supported) {
    passes.precache().Note("ray traced light visibility: not on this graphics card or backend (the shadow atlas alone shadows the lights)", 0);
    return;
  }
  if (!MakeLayoutAndShader(car_scene)) {
    passes.precache().Note("ray traced light visibility: a layout or a shader could not be made (the shadow atlas alone shadows the lights)", 0);
    return;
  }
  // THE DENOISER: one RtDenoise instance for each group of three lights (instances 2 to 4; the reflections' is 0 and the per-pixel bounce light's 1), the diffuse compile of the plain consumer's two stages
  // over 8 bit images and the visibility's lighter guides (RT_DN_VIS, RT_DN_OUT_UNORM8: rt_lights_rules.h "the memory").
  const HostShaderBlob spatial = RtDenoiseVisShader(false);
  const HostShaderBlob temporal = RtDenoiseVisShader(true);
  const auto v2_spatial = RtDenoiseV2VisShader(false);
  const auto v2_temporal = RtDenoiseV2VisShader(true);
  for (uint32_t g = 0; g < rt::kMaxImages; ++g) {
    denoise_[g].Initialize(device, frames, heap, passes, rt::kFirstDenoiseInstance + g, "rt lights", RtDenoise::Blob{spatial.data, spatial.size, spatial.name},
                           RtDenoise::Blob{temporal.data, temporal.size, temporal.name}, rt_denoise::Format::kRgba8);
    denoise_[g].InitializeV2({v2_spatial.data, v2_spatial.size, v2_spatial.name}, {v2_temporal.data, v2_temporal.size, v2_temporal.name});
    if (!denoise_[g].available()) {
      passes.precache().Note("ray traced light visibility: the denoiser could not be made (the shadow atlas alone shadows the lights)", 0);
      return;
    }
  }
  stats_ = device.CreateBuffer(plume::RenderBufferDesc::DefaultBuffer(rt::kStatBytes, kStorageFlags), "rt lights counters");
  readback_ = device.CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(rt::kStatBytes), "rt lights counters readback");
  if (!stats_ || !readback_) {
    passes.precache().Note("ray traced light visibility: the counters could not be made (the shadow atlas alone shadows the lights)", 0);
    stats_.reset();
    readback_.reset();
    return;
  }
  ready_ = true;
  passes.precache().Note("ray traced light visibility: made when first wanted (mcla_gpu_rt_lights)", 0);
}

bool RtLights::MakeLayoutAndShader(CarRtScene& scene) {
  // THE PASS SET: the rows, the three signal images, the two guides, the counters (registers unique inside the set: rt_lights_rules.h).
  pass_set_builder_.begin();
  rows_index_ = pass_set_builder_.addByteAddressBuffer(rt::kBindRows);
  signal_index_[0] = pass_set_builder_.addReadWriteTexture(rt::kBindSignal0);
  signal_index_[1] = pass_set_builder_.addReadWriteTexture(rt::kBindSignal1);
  signal_index_[2] = pass_set_builder_.addReadWriteTexture(rt::kBindSignal2);
  depth_index_ = pass_set_builder_.addReadWriteTexture(rt::kBindDepth);
  normal_index_ = pass_set_builder_.addReadWriteTexture(rt::kBindNormal);
  stats_index_ = pass_set_builder_.addReadWriteByteAddressBuffer(rt::kBindStats);
  pass_set_builder_.end();

  // The trace: the bindless textures (the linear depth image), the pass set, the ray tracing set, the push block.
  plume::RenderPipelineLayoutBuilder builder;
  builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
  const uint32_t texture_set = builder.addDescriptorSet(heap_->texture_set_builder());
  const uint32_t pass_set = builder.addDescriptorSet(pass_set_builder_);
  const uint32_t scene_set = builder.addDescriptorSet(scene.SetDesc());
  builder.addPushConstant(0, rt::kPushSpace, sizeof(rt::Push), plume::RenderShaderStageFlag::COMPUTE);
  builder.end();
  if (texture_set != rt::kTextureSet || pass_set != rt::kPassSet || scene_set != rt::kSceneSet) {
    REXLOG_ERROR("{} the trace layout's sets are not in the order the shader declares them", kPrefix);
    return false;
  }
  layout_ = device_->CreatePipelineLayout(builder, "rt lights trace layout");
  if (!layout_) {
    return false;
  }
  const HostShaderBlob blob = RtLightsTraceShader();
  shader_ = passes_->CreateShader(blob.data, blob.size, blob.name);
  return shader_ != nullptr;
}

void RtLights::Shutdown() {
  FinishSigma();
  for (auto& slot : sigma_) slot = {};
  sigma_history_free_.reset();
  for (auto& group : sigma_resolve_) group = {};
  sigma_work_.reset();
  sigma_route_.reset();
  sigma_start_.Reset();
  sigma_eligible_ = sigma_submitted_ = 0;
  sigma_history_free_mode_ = false;
  if (passes_) {
    passes_->precache().Stop();  // the host builder's functions name this object's layout and shader: stop it first
  }
  vol_lamps::SetWantedBy(vol_lamps::kWantedByRtLights, false);
  for (RtDenoise& d : denoise_) {
    d.Shutdown();
  }
  // The GPU is idle: nothing is retired, the objects just go.
  for (Slot& s : slots_) {
    s = Slot{};
  }
  for (HostImage& s : signal_) {
    s = HostImage{};
  }
  for (HostImage& d : depth_) {
    d = HostImage{};
  }
  normal_ = HostImage{};
  distance_ = HostImage{};
  distance_pipeline_.reset();
  distance_layout_.reset();
  distance_frame_ = distance_light_ = 0;
  stats_.reset();
  readback_.reset();
  readback_busy_ = false;
  pipeline_.reset();
  shader_.reset();
  layout_.reset();
  ready_ = false;
  wanted_ = false;
  ++generation_;
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  passes_ = nullptr;
  pass_timing_ = nullptr;
  car_scene_ = nullptr;
  world_ = nullptr;
  service_ = nullptr;
}

// ---------------------------------------------------------------------------
// the pipeline (made in the background the first time the pass is wanted: a frame never waits for a compile)
// ---------------------------------------------------------------------------

std::unique_ptr<plume::RenderPipeline> RtLights::MakePipeline() {
  if (!layout_ || !shader_) {
    return nullptr;
  }
  return device_->CreateComputePipeline(plume::RenderComputePipelineDesc(layout_.get(), shader_.get(), rt::kGroup, rt::kGroup, 1), "rt lights trace");
}

bool RtLights::PipelineReady() {
  if (pipeline_) {
    return true;
  }
  if (pipeline_failed_ || !passes_) {
    return false;
  }
  HostPrecache& precache = passes_->precache();
  if (!listed_) {
    listed_ = true;
    std::vector<HostPrecache::Item> items;
    items.push_back({PipelineKey(), "rt lights trace", [this] { return MakePipeline(); }});
    precache.AddLive("ray traced light visibility", std::move(items));
    REXLOG_INFO("{} the pass was wanted: its pipeline is made in the background, and the pass starts from the frame it is done", kPrefix);
  }
  if (!precache.Ready(PipelineKey())) {
    return false;
  }
  pipeline_ = precache.Acquire(PipelineKey(), "rt lights trace", [this] { return MakePipeline(); });
  if (!pipeline_) {
    pipeline_failed_ = true;
    REXLOG_ERROR("{} the pass's pipeline could not be made: no ray traced light visibility this session (the shadow atlas alone shadows the lights)", kPrefix);
  }
  return pipeline_ != nullptr;
}

// ---------------------------------------------------------------------------
// the images and the sets
// ---------------------------------------------------------------------------

void RtLights::RetireSets() {
  for (Slot& s : slots_) {
    for (uint32_t p = 0; p < 2; ++p) {
      if (frames_) {
        frames_->Retire(std::move(s.set[p]));
      }
      s.set[p].reset();
      s.set_key[p] = 0;
    }
  }
}

void RtLights::ReleaseImages() {
  ReleaseSigma();
  RetireSets();
  if (passes_) {
    for (HostImage& s : signal_) {
      if (s.texture) passes_->ReleaseImage(s);
    }
    for (HostImage& d : depth_) {
      if (d.texture) passes_->ReleaseImage(d);
    }
    if (normal_.texture) passes_->ReleaseImage(normal_);
    if (distance_.texture) passes_->ReleaseImage(distance_);
  }
  ++image_serial_;
  image_width_ = image_height_ = image_groups_ = 0;
  have_prev_ = false;
  raw_frame_ = false;
  history_frames_ = 0;
  for (RtDenoise& d : denoise_) {
    d.ResetHistory();
  }
}

bool RtLights::EnsureImages(uint32_t width, uint32_t height, uint32_t groups) {
  if (signal_[0].texture && image_width_ == width && image_height_ == height && image_groups_ >= groups) {
    return true;
  }
  ReleaseImages();
  bool ok = true;
  // the visibility in 8 bits (rt_lights_rules.h "the memory"): the signals RGBA8, the depth guides R16F, the normal and the share one RGBA8 snorm image
  for (uint32_t g = 0; g < groups && ok; ++g) {
    ok = passes_->EnsureImage(signal_[g], width, height, plume::RenderFormat::R8G8B8A8_UNORM, "rt lights signal", kImageFlags) && signal_[g].slot <= 0xFFFEu;
  }
  // the denoiser's guides name their images by 16 bit slots (rt_denoise_rules.h plain::)
  ok = ok && passes_->EnsureImage(depth_[0], width, height, plume::RenderFormat::R16_FLOAT, "rt lights depth 0", kImageFlags) &&
       passes_->EnsureImage(depth_[1], width, height, plume::RenderFormat::R16_FLOAT, "rt lights depth 1", kImageFlags) &&
       passes_->EnsureImage(normal_, width, height, plume::RenderFormat::R8G8B8A8_SNORM, "rt lights normal and share", kImageFlags);
  ok = ok && depth_[0].slot <= 0xFFFEu && depth_[1].slot <= 0xFFFEu && normal_.slot <= 0xFFFEu;
  if (!ok) {
    ReleaseImages();
    return false;
  }
  image_width_ = width;
  image_height_ = height;
  image_groups_ = groups;
  ++image_serial_;
  REXLOG_INFO("{} the pass's images: {}x{} (the mask: the traced size {}x{} over a step of {}), {} group(s) of three lights, {:.1f} MiB with the denoisers' own four a group (8 bit signals, R16F depth guides, one "
              "RGBA8 snorm normal and share image); part 1 held {:.1f} MiB for the same",
              kPrefix, width, height, in_.traced[0], in_.traced[1], step_, groups, double(rt::HeldBytes(width, height, groups)) / (1024.0 * 1024.0),
              double(rt::HeldBytesPart1(in_.traced[0], in_.traced[1], groups)) / (1024.0 * 1024.0));
  return true;
}

bool RtLights::EnsureSlot(uint32_t frame_slot) {
  Slot& s = slots_[frame_slot];
  if (!s.rows) {
    s.rows = device_->CreateBuffer(plume::RenderBufferDesc::UploadBuffer(rt::kRowsAlloc, plume::RenderBufferFlag::STORAGE), "rt lights rows");
    if (!s.rows) {
      return false;
    }
  }
  for (uint32_t p = 0; p < 2; ++p) {
    const uint64_t key = (image_serial_ << 1) | p;
    if (s.set[p] && s.set_key[p] == key) {
      continue;
    }
    if (s.set[p] && frames_) {
      frames_->Retire(std::move(s.set[p]));
    }
    s.set[p] = device_->CreateDescriptorSet(pass_set_builder_, rt::kSetViews, 0, "rt lights set");  // seven views: D3D12 sizes a set by this count (descriptor_count_test reads it)
    if (!s.set[p]) {
      return false;
    }
    s.set[p]->setBuffer(rows_index_, s.rows.get(), rt::kRowsAlloc);
    for (uint32_t g = 0; g < rt::kMaxImages; ++g) {
      const HostImage& image = g < image_groups_ ? signal_[g] : signal_[0];   // a group this frame does not write is bound to the first image (the shader never writes it)
      s.set[p]->setTexture(signal_index_[g], image.texture.get(), Layout::GENERAL, image.view.get());
    }
    s.set[p]->setTexture(depth_index_, depth_[p].texture.get(), Layout::GENERAL, depth_[p].view.get());
    s.set[p]->setTexture(normal_index_, normal_.texture.get(), Layout::GENERAL, normal_.view.get());
    s.set[p]->setBuffer(stats_index_, stats_.get(), rt::kStatBytes);
    s.set_key[p] = key;
  }
  return true;
}

bool RtLights::MakeDistancePipeline() {
  distance_builder_.begin();
  distance_builder_.addByteAddressBuffer(rt::kBindRows);
  distance_builder_.addReadWriteTexture(rt::kBindSignal0);
  distance_builder_.end();
  plume::RenderPipelineLayoutBuilder builder;
  builder.begin(false, false);
  builder.addDescriptorSet(heap_->texture_set_builder());
  builder.addDescriptorSet(distance_builder_);
  builder.addDescriptorSet(car_scene_->SetDesc());
  builder.addPushConstant(0, rt::kPushSpace, sizeof(rt::Push), plume::RenderShaderStageFlag::COMPUTE);
  builder.end();
  distance_layout_ = device_->CreatePipelineLayout(builder, "local shadow distance layout");
  const auto blob = RtLightsDistanceShader();
  auto shader = passes_->CreateShader(blob.data, blob.size, blob.name);
  if (!distance_layout_ || !shader) return false;
  distance_pipeline_ = device_->CreateComputePipeline({distance_layout_.get(), shader.get(), rt::kGroup, rt::kGroup, 1},
                                                      "local shadow distance");
  return bool(distance_pipeline_);
}

bool RtLights::RecordDistance(plume::RenderCommandList& list, uint32_t row_index, uint32_t side) {
  if (!distance_pipeline_ && !MakeDistancePipeline()) return false;
  if (!passes_->EnsureImage(distance_, image_width_, image_height_, plume::RenderFormat::R32G32B32A32_FLOAT,
                            "local shadow distance carrier", kImageFlags)) return false;
  auto set = device_->CreateDescriptorSet(distance_builder_, 2, 0, "local shadow distance set");
  if (!set) return false;
  auto& slot = slots_[in_.frame_slot];
  set->setBuffer(0, slot.rows.get(), rt::kRowsAlloc);
  set->setTexture(1, distance_.texture.get(), Layout::GENERAL, distance_.view.get());
  list.barriers(Stage::COMPUTE, plume::RenderTextureBarrier(distance_.texture.get(), Layout::GENERAL));
  rt::Push push{};
  push.slots[0] = in_.lin_slot;
  push.slots[2] = row_index;
  push.slots[3] = side;
  list.setComputePipelineLayout(distance_layout_.get());
  list.setComputeDescriptorSet(heap_->texture_set(), rt::kTextureSet);
  list.setComputeDescriptorSet(set.get(), rt::kPassSet);
  list.setComputeDescriptorSet(car_scene_->View().set, rt::kSceneSet);
  list.setPipeline(distance_pipeline_.get());
  list.setComputePushConstants(0, &push, 0, sizeof(push));
  list.dispatch(rt::Groups(image_width_), rt::Groups(image_height_), 1);
  list.barriers(Stage::GRAPHICS_AND_COMPUTE, plume::RenderTextureBarrier(distance_.texture.get(), Layout::SHADER_READ));
  distance_.layout = Layout::SHADER_READ;
  frames_->Retire(std::move(set));
  if (row_index != 0) return true;
  distance_frame_ = frame_;
  const auto& row = rows_[0];
  const uint64_t light = channels_.id[row.channel];
  if (light != distance_light_) {
    REXLOG_INFO("{} distance frame {} light {} slot {} emitter ({:.4f}, {:.4f}, {:.4f}) radius {:.4f} m",
                kPrefix, frame_, light, row.channel, row.row0[0], row.row0[1], row.row0[2], row.row2[3]);
    distance_light_ = light;
  }
  return true;
}

uint64_t RtLights::HeldBytes() const {
  uint64_t bytes = uint64_t(distance_.width) * distance_.height * 16;
  if (signal_[0].texture) {
    bytes += uint64_t(image_width_) * image_height_ * (uint64_t(image_groups_) * rt::kSignalBytes + rt::kGuideBytes);   // the signals 4 a group, the two depth guides and the normal and share image 8 (RtDenoise's own below)
  }
  for (const RtDenoise& d : denoise_) {
    bytes += d.HeldBytes();
  }
  for (const Slot& s : slots_) {
    bytes += s.rows ? rt::kRowsAlloc : 0u;
  }
  return bytes;
}

// ---------------------------------------------------------------------------
// the frame
// ---------------------------------------------------------------------------

bool RtLights::SampleEnabled() {
  mode_ = rt::ParseMode(ModeSetting().Get());
  return ready_ && service_ != nullptr && gpu_class::CurrentRtRung() != gpu_class::RtTier::kNone && rt::Wanted(mode_);
}

void RtLights::BeginFrame(bool pass_runs, bool ultra, bool garage) {
  FinishSigma();
  namespace st = larecomp::settings;
  ultra_ = ultra;
  k_setting_ = int(st::mcla_gpu_rt_lights_k.Get());
  radius_setting_ = st::mcla_gpu_rt_lights_radius.Get();
  rays_ = rt::ClampRays(int(st::mcla_gpu_rt_lights_rays.Get()));
  view_ = rt::ClampView(int(st::mcla_gpu_rt_lights_view.Get()));
  check_ = rt::ClampCheck(int(st::mcla_gpu_rt_lights_check.Get()));
  scale_setting_ = int(st::mcla_gpu_rt_lights_scale.Get());
  lamp_slot_ = st::mcla_gpu_rt_lights_lamp_slot.Get() != 0;
  blue_ = st::mcla_gpu_noise_blue.Get();
  wanted_ = false;
  const bool want = pass_runs && ready_ && service_ != nullptr &&
                    gpu_class::CurrentRtRung() != gpu_class::RtTier::kNone && rt::Wanted(mode_);
  if (want) {
    // Reuse the city budget of Sun Shadows RT when selected.
    city_rt::Level level = city_rt::LevelForRung(gpu_class::Current(), gpu_class::CurrentRtTier(), city_rt::ParseChoice(ShadowsSetting().Get()));
    if (level == city_rt::Level::kOff) {
      level = city_rt::Level::kHigh;
    }
    rt_scene::Needs needs;
    needs.cars = true;
    if (!garage) {
      needs.city = level;
      needs.city_radius = float(st::mcla_gpu_city_rt_radius.Get());
    }
    service_->Want(rt_scene::Consumer::kRtLights, needs);
    wanted_ = true;
  }
  denoiser::NoteConsumer(rr::Consumer::kRtLights, wanted_);   // Reports whether the effect is wanted for this frame before the denoiser reads its consumers.
  if (want != lamp_hook_on_) {
    lamp_hook_on_ = want;
    vol_lamps::SetWantedBy(vol_lamps::kWantedByRtLights, want);   // the game's lamp list hook runs while a reader wants the list
  }
}

uint32_t RtLights::AppendLampLights(const float position[3], std::vector<larecomp::gpu::Light>* extras) {
  if (!wanted_ || !ready_ || extras == nullptr) {
    return 0;
  }
  bool stale = false;
  if (vol_lamps::Global().Latest(&list_, &list_seq_, &stale, kListMaxAge)) {
    // a new copy of the list
  }
  if (stale) {
    list_.clear();
    list_seq_ = 0;
  }
  if (list_.empty()) {
    return 0;
  }
  const uint32_t k = rt::ClampK(k_setting_, ultra_);
  la::View view;
  view.have_eye = true;
  for (int i = 0; i < 3; ++i) {
    view.eye[i] = double(position[i]);
  }
  struct Scored {
    double score;
    uint64_t id;
    uint32_t index;
  };
  std::vector<Scored> scored;
  scored.reserve(list_.size());
  for (uint32_t i = 0; i < list_.size(); ++i) {
    const la::Lamp lamp = la::FromGameLamp(list_[i]);
    if (!la::Usable(lamp)) {
      continue;
    }
    const double score = la::Score(lamp, view);
    if (score > 0.0) {
      scored.push_back({score, lamp.id, i});
    }
  }
  std::sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) { return a.score != b.score ? a.score > b.score : a.id < b.id; });
  uint32_t added = 0;
  for (const Scored& s : scored) {
    if (added >= k) {
      break;
    }
    bool present = false;
    for (const lg::Light& l : *extras) {
      present = present || l.id == s.id;
    }
    if (present) {
      continue;   // the atlas's provider handed it over already (with its views)
    }
    const la::Lamp lamp = la::FromGameLamp(list_[s.index]);
    la::LampRef none;   // no views: the lamp has only its ray
    extras->push_back(la::MakePassLight(lamp, none, la::LampMode::kSubtract));
    ++added;
  }
  lamps_handed_ += added;
  return added;
}

void RtLights::Fail(rt::Why why, ll::Selection* selection) {
  why_ = why;
  CountWhy(why);
  masks_ = rt::MaskFrame{};
  result_.fill(nullptr);
  if (selection != nullptr) {
    ll::TrimSelection(selection);   // a lamp handed over for a ray that will not come has no source of visibility: it must not be added on top of the grid's
  }
}

bool RtLights::Plan(const Inputs& in, ll::Selection* selection) {
  masks_ = rt::MaskFrame{};
  result_.fill(nullptr);
  frame_ = in.frame;
  in_ = in;
  light_count_ = 0;
  if (selection == nullptr) {
    return false;
  }
  rt::Facts facts;
  facts.wanted = wanted_ && ready_;
  facts.device_ok = ready_;
  facts.scene_ok = car_scene_ != nullptr && car_scene_->View().scene_valid && car_scene_->View().set != nullptr;
  if (world_ != nullptr && world_->initialized() && world_->Valid()) {
    const RtWorldFrame::Current world = world_->current();
    const uint32_t needed = rt_world::kWorldValid | rt_world::kWorldCameraKnown;
    facts.world_ok = world.decoded.Valid() && (world.decoded.flags & needed) == needed;
  }
  facts.depth_ok = in.lin_slot != lg::kNoLightSlot && in.traced[0] != 0 && in.traced[1] != 0 && in.traced[0] <= 0xFFFFu && in.traced[1] <= 0xFFFFu && in.tan_x > 0.0f && in.tan_y > 0.0f &&
                   in.frame_slot < kFramesInFlight;
  facts.lights = 1;
  facts.pipelines_ready = true;
  facts.resources_ok = true;
  rt::Why why = rt::Decide(facts);
  if (why != rt::Why::kRuns) {
    Fail(why, selection);
    return false;
  }

  // THE PICK: the top K of the lights the pass is going to draw, a light that held a channel scoring more.
  k_ = rt::ClampK(k_setting_, ultra_);
  groups_ = rt::ImagesFor(k_);
  const float eye[3] = {in.position[0], in.position[1], in.position[2]};
  std::array<uint64_t, rt::kMaxLights> held = {};
  uint32_t held_count = 0;
  for (uint64_t id : channels_.id) {
    if (id != 0) {
      held[held_count++] = id;
    }
  }
  const rt::Pick pick = rt::SelectTopK(selection->lights.data(), selection->count, eye, held.data(), held_count, k_, lamp_slot_);
  facts.lights = pick.count;
  why = rt::Decide(facts);
  if (why != rt::Why::kRuns) {
    Fail(why, selection);
    return false;
  }
  // The pipelines are asked for only now (and listed with the host precache, the denoisers' two stages included), the images made after them: a frame never waits for a compile.
  facts.pipelines_ready = false;
  facts.resources_ok = false;
  if (rt::Decide(facts) == rt::Why::kPipelines) {
    bool ready = PipelineReady();
    for (uint32_t g = 0; g < groups_; ++g) {
      const bool spatial = denoise_[g].SpatialReady();
      const bool temporal = denoise_[g].TemporalReady();
      ready = ready && spatial && temporal;
    }
    facts.pipelines_ready = ready;
  }
  if (rt::Decide(facts) == rt::Why::kResources) {
    // the mask: the traced size over the step (half where it is taller than 720 lines, or as mcla_gpu_rt_lights_scale says)
    step_ = rt::StepFor(scale_setting_, in.traced[0], in.traced[1]);
    facts.resources_ok = EnsureImages(rt::MaskExtent(in.traced[0], step_), rt::MaskExtent(in.traced[1], step_), groups_) && EnsureSlot(in.frame_slot);
  }
  why = rt::Decide(facts);
  if (why != rt::Why::kRuns) {
    Fail(why, selection);
    return false;
  }
  why_ = rt::Why::kRuns;
  CountWhy(why_);

  // THE CHANNELS: a light keeps its channel while it is picked; a group whose owners changed starts its history again (RecordDenoise).
  const rt::Assigned assigned = rt::AssignChannels(channels_, pick.id.data(), pick.count, groups_ * rt::kChannelsPerImage);
  channels_ = assigned.now;
  pending_reset_ |= assigned.ChangedGroups();
  light_count_ = pick.count;
  for (uint32_t i = 0; i < pick.count; ++i) {
    const lg::Light& l = selection->lights[pick.index[i]];
    rows_[i] = rt::MakeGpuRtLight(l, assigned.channel_of_wanted[i], radius_setting_);
    classes_[i] = rt::ClassOf(l);
  }
  ll::AnnotateSelection(channels_, selection);
  ll::TrimSelection(selection);

  // THE CAMERA and the history: the last run's pose and lens, valid when that run was the previous frame's at this size and the camera did not cut.
  for (int a = 0; a < 3; ++a) {
    pose_.position[a] = double(in.position[a]);
    pose_.right[a] = double(in.right[a]);
    pose_.up[a] = double(in.up[a]);
    pose_.forward[a] = double(in.forward[a]);
  }
  tan_[0] = in.tan_x;
  tan_[1] = in.tan_y;
  raw_frame_ = raw_requested_;   // Ray Reconstruction takes this frame (the switch is on): no filter, the light pass reads the signal
  history_ok_ = have_prev_ && prev_frame_ + 1 == in.frame && prev_pause_fx_ == in.pause_fx &&
                prev_size_[0] == image_width_ && prev_size_[1] == image_height_ && prev_step_ == step_ &&
                !rt::CameraCut(prev_pose_.position, pose_.position, prev_pose_.forward, pose_.forward);
  if (!history_ok_) {
    for (RtDenoise& d : denoise_) {
      d.ResetHistory();
    }
    history_frames_ = 0;
  }
  stats_frame_ = in.frame % rt::kStatsEvery == 0;

  // THE ROWS: the header and the lights, into this frame slot's upload buffer.
  Slot& slot = slots_[in.frame_slot];
  void* mapped = slot.rows->map();
  if (mapped == nullptr) {
    Fail(rt::Why::kResources, selection);
    return false;
  }
  rt::GpuRtHeader header{};
  header.width = image_width_;
  header.height = image_height_;
  header.step = step_;
  header.traced_width = in.traced[0];
  header.traced_height = in.traced[1];
  header.frame = uint32_t(in.frame);
  header.flags = (stats_frame_ ? rt::kFlagStats : 0u) | (check_ == rt::kCheckVisible ? rt::kFlagCheckVisible : 0u) | (check_ == rt::kCheckBlocked ? rt::kFlagCheckBlocked : 0u) | (blue_ ? rt::kFlagBlue : 0u);
  header.light_count = light_count_;
  header.rays = rays_;
  header.tan_x = in.tan_x;
  header.tan_y = in.tan_y;
  header.max_range = rt::kMaxRangeMetres;
  header.city_safe_range = service_->SafeCityReceiverRange();
  if (const int64_t update = scene_noise::CurrentUpdate(); update >= 0) {
    REXLOG_DEBUG("{} frame {} scene update {}: safe city receiver range {:.3f} m", kPrefix, in.frame, update, header.city_safe_range);
  }
  std::array<uint8_t, rt::kRowsAlloc> bytes = {};
  std::memcpy(bytes.data(), &header, sizeof(header));
  std::memcpy(bytes.data() + rt::kRowsHeaderBytes, rows_.data(), size_t(light_count_) * sizeof(rt::GpuRtLight));
  std::memcpy(mapped, bytes.data(), rt::kRowsAlloc);
  slot.rows->unmap();
  return true;
}

void RtLights::RecordTrace(plume::RenderCommandList* list) {
  if (why_ != rt::Why::kRuns || !list || light_count_ == 0 || frame_ != in_.frame) {
    return;
  }
  Slot& slot = slots_[in_.frame_slot];
  const CarRtView& view = car_scene_->View();
  if (!pipeline_ || !view.set) {
    return;
  }
  std::array<plume::RenderTextureBarrier, 5> writes;
  uint32_t write_count = 0;
  // EVERY signal image the pass set binds goes to GENERAL, not only this frame's groups: after K went down (6 to 3) the images of the groups no longer traced stay bound at u2/u3 (EnsureSlot binds
  // image_groups_ of them) and would sit in the read state the denoiser left them in; the shader names them (the guarded stores), so Vulkan validation checks their layout.
  for (uint32_t g = 0; g < std::max(groups_, std::min(image_groups_, rt::kMaxImages)); ++g) {
    writes[write_count++] = plume::RenderTextureBarrier(signal_[g].texture.get(), Layout::GENERAL);
    signal_[g].layout = Layout::GENERAL;
  }
  writes[write_count++] = plume::RenderTextureBarrier(depth_[parity_].texture.get(), Layout::GENERAL);
  writes[write_count++] = plume::RenderTextureBarrier(normal_.texture.get(), Layout::GENERAL);
  const plume::RenderBufferBarrier buffers[1] = {{stats_.get(), plume::RenderBufferAccess::READ | plume::RenderBufferAccess::WRITE}};
  list->barriers(Stage::COMPUTE, buffers, 1, writes.data(), write_count);
  normal_.layout = depth_[parity_].layout = Layout::GENERAL;
  rt::Push push = {};
  push.slots[0] = in_.lin_slot;
  push.slots[1] = groups_;
  list->setComputePipelineLayout(layout_.get());
  list->setComputeDescriptorSet(heap_->texture_set(), rt::kTextureSet);
  list->setComputeDescriptorSet(slot.set[parity_].get(), rt::kPassSet);
  list->setComputeDescriptorSet(view.set, rt::kSceneSet);
  list->setPipeline(pipeline_.get());
  list->setComputePushConstants(0, &push, 0, sizeof(push));
  list->dispatch(rt::Groups(image_width_), rt::Groups(image_height_), 1);   // one thread a mask texel
  ran_frame_ = frame_;
  sigma_requested_ = !raw_frame_ && check_ == rt::kCheckOff &&
      denoiser::RequestsNrd(denoiser::ReadOverride().For(denoiser::Site::kLocalShadows));
  if (!sigma_requested_) {
    if (mc::cinematic::CaptureVisualMask() & vis::Bit(vis::kLocalShadowHit)) {
      RecordDistance(*list, 0);
    } else if (distance_.texture) {
      passes_->ReleaseImage(distance_);
      distance_light_ = 0;
    }
  }
}

void RtLights::ReleaseSigma() {
  if (sigma_history_free_) sigma_history_free_->Release();
  if (passes_) {
    for (auto& group : sigma_resolve_) {
      for (auto& image : group) passes_->ReleaseImage(image);
    }
  }
  for (auto& slot : sigma_) {
    if (slot.pass) slot.pass->Release();
    if (slot.second_pass) slot.second_pass->Release();
    slot.light = 0;
  }
}

void RtLights::FinishSigma() {
  for (auto& slot : sigma_) {
    if (slot.pass) slot.pass->FinishRecording();
    if (slot.second_pass) slot.second_pass->FinishRecording();
  }
  if (!sigma_work_ || *sigma_work_->work == FrameWorkStatus::kRecording) return;
  auto& work = *sigma_work_;
  work.outcome.submission = *work.work == FrameWorkStatus::kDiscarded ? denoiser::Submission::kDropped
                                                                    : denoiser::Submission::kSubmitted;
  const auto result = denoiser::Complete(work.plan, work.outcome);
  const auto handoff = denoiser::HistoryChange(sigma_route_ ? sigma_route_->used : std::nullopt, result);
  if (result.used != denoiser::Route::kNrd && handoff.nrd != denoiser_history::Cause::kNone) ReleaseSigma();
  if (!sigma_route_ || sigma_route_->reason != result.reason) {
    REXLOG_INFO("[denoiser] local-shadows frame {} wanted {} used {} reason {} handoff {}", work.frame, denoiser::Name(result.wanted),
                result.used ? denoiser::Name(*result.used) : "none", denoiser::Name(result.reason), handoff.changed);
  }
  const uint32_t submitted = result.used == denoiser::Route::kNrd ? std::popcount(work.used) : 0;
  if (work.capture_update) {
    std::string pairs;
    for (uint32_t i = 0; i < work.pair_count; ++i) {
      const auto& pair = work.pairs[i];
      if (!rt::SigmaPairConfirmed(result.used == denoiser::Route::kNrd, work.used, pair.channel)) continue;
      const auto& a = pair.emitter[0];
      const auto& b = pair.emitter[1];
      pairs += std::format(" light {:#x} channel {} emitter0 ({:.3f},{:.3f},{:.3f}) emitter1 ({:.3f},{:.3f},{:.3f})",
                           pair.light, pair.channel, a[0], a[1], a[2], b[0], b[1], b[2]);
    }
    if (!pairs.empty()) REXLOG_DEBUG("{} SIGMA headlight update {} frame {}{}", kPrefix, *work.capture_update, work.frame, pairs);
  }
  if (submitted != sigma_submitted_ || work.eligible != sigma_eligible_) {
    REXLOG_INFO("{} SIGMA frame {} submitted {} of {} eligible lights ({})", kPrefix, work.frame, submitted,
                work.eligible, sigma_history_free_mode_ ? "history-free" : "stable");
    sigma_submitted_ = submitted;
    sigma_eligible_ = work.eligible;
  }
  const uint32_t reassigned = work.reassigned & work.used;
  const uint32_t restarted = work.restarted & work.used;
  if (submitted && (reassigned || (restarted && !sigma_history_free_mode_))) {
    REXLOG_INFO("{} SIGMA frame {} restarted slots {:#x}, reassigned slots {:#x}", kPrefix,
                work.frame, restarted, reassigned);
  }
  if (result.used) sigma_route_ = result;
  sigma_work_.reset();
}

void RtLights::ConfirmSigmaMasks(const rt::MaskFrame& masks, uint32_t drawn_channels) {
  if (!sigma_work_ || !masks.valid || masks.rr_raw) return;
  auto& work = *sigma_work_;
  for (uint32_t group = 0; group < masks.images; ++group) {
    if (masks.slot[group] == work.slots[group]) work.used |= work.channels[group] & drawn_channels;
  }
  if (work.used) work.outcome.nrd = denoiser::NrdResult::kRecorded;
}

bool RtLights::RecordSigma(plume::RenderCommandList& list, bool owned_input, bool* start_failed, bool* start_ready,
                           std::array<uint32_t, rt::kMaxImages>* recorded_channels) {
  using namespace denoiser;
  if (start_failed) *start_failed = false;
  if (start_ready) *start_ready = false;
  if (recorded_channels) recorded_channels->fill(0);
  if (!sigma_requested_) {
    if (sigma_route_) ReleaseSigma();
    sigma_route_.reset();
    sigma_eligible_ = sigma_submitted_ = 0;
    return false;
  }
  if (sigma_work_) return false;
  const bool history_free = larecomp::settings::mcla_gpu_rt_lights_history_free.Get();
  if (history_free != sigma_history_free_mode_) {
    ReleaseSigma();
    sigma_history_free_mode_ = history_free;
    sigma_eligible_ = sigma_submitted_ = 0;
  }
  const uint32_t active = rt::SigmaChannels(rows_.data(), light_count_);
  const uint32_t expected = active;
  for (uint32_t channel = 0; channel < sigma_.size(); ++channel) {
    auto& slot = sigma_[channel];
    if ((active & (1u << channel)) == 0 && slot.light) {
      if (slot.pass) slot.pass->Release();
      if (slot.second_pass) slot.second_pass->Release();
      slot.light = 0;
    }
  }
  auto& adapter = history_free ? sigma_history_free_ : sigma_[0].pass;
  if (active && !adapter) {
    const auto mode = history_free ? NrdSigmaPass::Mode::kLocalHistoryFree : NrdSigmaPass::Mode::kLocal;
    adapter = std::make_unique<NrdSigmaPass>(*device_, *frames_, *passes_, mode);
  }
  const auto plan = Select({.choice = Choice::kNrd, .usable = true, .has_adapter = active != 0,
      .component_ready = adapter && adapter->available() && !sigma_start_.unavailable(), .guides_ready = true});
  const auto work = frames_->TrackWork();
  if (!work) return false;
  SigmaWork pending{work, plan, {.owned = owned_input}, frame_, uint32_t(std::popcount(active))};
  const auto stamp = vis::CurrentFrameStamp(vis::Bit(vis::kFinal));
  if (stamp.tagged && (stamp.mask & vis::Bit(vis::kFinal))) pending.capture_update = stamp.update;
  if (plan.try_nrd_after_vendor) {
    rgd::CameraInputs camera;
    std::ranges::copy(in_.right, camera.right);
    std::ranges::copy(in_.up, camera.up);
    std::ranges::copy(in_.forward, camera.forward);
    std::ranges::copy(in_.position, camera.position);
    std::ranges::copy(in_.lin, camera.lin);
    camera.tan_half_fov[0] = tan_[0];
    camera.tan_half_fov[1] = tan_[1];
    const auto matrices = rgd::BuildCamera(camera, true);
    denoiser_capture::Camera view;
    view.jitter = std::array{rgd::JitterAtSize(in_.jitter[0], in_.render[0], in_.traced[0]),
                             rgd::JitterAtSize(in_.jitter[1], in_.render[1], in_.traced[1])};
    std::ranges::copy(matrices.view, view.world_to_view.begin());
    std::ranges::copy(matrices.projection, view.view_to_clip.begin());
    for (size_t i = 0; i < 16; i += 4) view.view_to_clip[i + 2] = view.view_to_clip[i + 3] - view.view_to_clip[i + 2];
    const auto guide = denoiser_capture::MakeBounceGuideView(view, in_.position, {0, 0, in_.traced[0], in_.traced[1]},
        {0, 0, image_width_, image_height_}, step_);
    const float pixels_at_one_metre = float(in_.traced[1]) / (2.0f * float(step_) * tan_[1]);
    // Reuse the distance image in command order. Leave the first row in the capture stream.
    for (uint32_t i = light_count_; i-- > 0;) {
      const auto& row = rows_[i];
      auto& slot = sigma_[row.channel];
      pending.outcome.nrd = NrdResult::kRecordFailed;
      const uint64_t light = channels_.id[row.channel];
      const bool reassigned = light != slot.light;
      const uint32_t group = rt::ImageOf(row.channel);
      const uint32_t emitters = rt::SigmaEmitters(row.flags);
      bool complete_light = true, restarted_light = false;
      for (uint32_t side = 0; side < emitters; ++side) {
        auto& pass = history_free ? adapter : (side ? slot.second_pass : slot.pass);
        if (!pass) pass = std::make_unique<NrdSigmaPass>(*device_, *frames_, *passes_, NrdSigmaPass::Mode::kLocal);
        bool failed = false;
        if (!pass->Prepare(image_width_, image_height_, &failed)) {
          if (start_failed && failed) *start_failed = true;
          complete_light = false;
          break;
        }
        if (!RecordDistance(list, i, side)) {
          if (start_failed) *start_failed = true;
          complete_light = false;
          break;
        }
        const float sign = emitters == 1 ? 0.0f : side == 0 ? 1.0f : -1.0f;
        const std::array emitter{row.row0[0] + sign * row.row2[0], row.row0[1] + sign * row.row2[1],
                                 row.row0[2] + sign * row.row2[2], row.row2[3]};
        const auto direction = rt::SigmaDirection(row, in_.position, side);
        const float to_light[]{direction[0], direction[1], direction[2]};
        const bool reset = rt::SigmaRestart(history_ok_, reassigned, slot.emitter[side], emitter);
        HostImage* output = nullptr;
        if (history_free) {
          auto& pair = sigma_resolve_[group];
          output = &pair[result_[group] == &pair[0] ? 1 : 0];
          if (!passes_->EnsureImage(*output, image_width_, image_height_, plume::RenderFormat::R8G8B8A8_UNORM,
                                   "local SIGMA resolve", kImageFlags)) {
            complete_light = false;
            break;
          }
        }
        bool restarted = false;
        denoiser::StartAttempt start = denoiser::StartAttempt::kNone;
        const NrdSigmaPass::LocalShadow local{distance_, normal_, rt::ComponentOf(row.channel) |
                                               (side ? 4u : 0u) | (emitters == 2 ? 8u : 0u),
                                               output, &restarted};
        const auto* image = pass->Record(list, depth_[parity_], *result_[group], guide,
                                         to_light, pixels_at_one_metre, frame_, reset, &local, &start);
        if (start_failed && start == denoiser::StartAttempt::kFailed) *start_failed = true;
        if (start_ready && start == denoiser::StartAttempt::kReady) *start_ready = true;
        if (!image) {
          complete_light = false;
          break;
        }
        if (result_[group]->slot != pending.slots[group]) pending.channels[group] = 0;
        pending.slots[group] = image->slot;
        result_[group] = image;
        restarted_light |= restarted;
        slot.emitter[side] = emitter;
      }
      if (complete_light) {
        const uint32_t bit = 1u << row.channel;
        pending.channels[group] |= bit;
        if (pending.capture_update && rt::SigmaHeadlightPair(row.flags, classes_[i])) {
          pending.pairs[pending.pair_count++] = {light, row.channel, slot.emitter};
        }
        if (restarted_light) pending.restarted |= bit;
        if (reassigned && slot.light) pending.reassigned |= bit;
        slot.light = light;
      } else if (!history_free) {
        if (slot.pass) slot.pass->Release();
        if (slot.second_pass) slot.second_pass->Release();
        slot.light = 0;
      }
    }
  }
  uint32_t recorded = 0;
  for (uint32_t channels : pending.channels) recorded |= channels;
  const bool complete = rt::SigmaComplete(expected, recorded);
  if (recorded_channels) *recorded_channels = pending.channels;
  sigma_work_ = std::move(pending);
  return complete;
}

// In a Ray Reconstruction frame, RtDenoise is skipped. The light pass reads the one-sample-per-pixel signal directly (the table's slots are the signal
// images': the shader reads them like any other, depth guided and bilinear), so the signals go to the read state of both stages; the guides too (the pixel stage never reads them, the next frame's
// temporal stage might: a frame that is not raw follows). No history is written: the next frame that is not raw starts it again (have_prev_ false: Plan resets the denoisers). A visibility has no hit
// distance to give the guide pass.
// What this frame hands the light pass (the filtered frame fills the results' slots in, the raw frame has none).
rt::MaskInputs RtLights::MakeMaskInputs() const {
  rt::MaskInputs mi;
  mi.images = groups_;
  mi.width = image_width_;
  mi.height = image_height_;
  mi.step = step_;
  mi.traced_width = in_.traced[0];
  mi.traced_height = in_.traced[1];
  mi.lin_slot = in_.lin_slot;
  mi.view = view_;
  for (uint32_t g = 0; g < groups_; ++g) {
    mi.signal_slot[g] = signal_[g].slot;
  }
  return mi;
}

void RtLights::RecordRaw(plume::RenderCommandList* list) {
  std::array<plume::RenderTextureBarrier, 6> reads;
  uint32_t count = 0;
  for (uint32_t g = 0; g < groups_; ++g) {
    reads[count++] = plume::RenderTextureBarrier(signal_[g].texture.get(), Layout::SHADER_READ);
    signal_[g].layout = Layout::SHADER_READ;
  }
  reads[count++] = plume::RenderTextureBarrier(depth_[parity_].texture.get(), Layout::SHADER_READ);
  reads[count++] = plume::RenderTextureBarrier(normal_.texture.get(), Layout::SHADER_READ);
  list->barriers(Stage::GRAPHICS_AND_COMPUTE, nullptr, 0, reads.data(), count);
  depth_[parity_].layout = normal_.layout = Layout::SHADER_READ;
  rt::MaskInputs mi = MakeMaskInputs();
  mi.raw = true;
  masks_ = rt::MakeMaskFrame(mi);
  // the filter's history is the last FILTERED result: it is not this frame's, so the next frame that is filtered starts it again
  have_prev_ = false;
  history_frames_ = 0;
  for (RtDenoise& d : denoise_) {
    d.ResetHistory();
  }
  parity_ ^= 1u;
  ran_since_present_ = true;
  ++frames_run_;
  ++raw_frames_;
  for (uint32_t i = 0; i < light_count_; ++i) {
    ++class_lights_[size_t(classes_[i])];
  }
  if (!raw_logged_) {
    raw_logged_ = true;
    REXLOG_INFO("{} frame {}: a RAW frame (Ray Reconstruction takes it: the filter does not run, the light pass reads the 1 spp visibility; logged once, the count is in the census)", kPrefix, in_.frame);
  }
}

void RtLights::RecordDenoise(plume::RenderCommandList* list) {
  if (why_ != rt::Why::kRuns || !list || ran_frame_ != frame_) {
    return;
  }
  if (raw_frame_) {
    RecordRaw(list);
    return;
  }
  const uint32_t prev = parity_ ^ 1u;
  // the groups whose channels changed owner since the last run start their history again
  for (uint32_t g = 0; g < rt::kMaxImages; ++g) {
    if ((pending_reset_ & (1u << g)) != 0u) {
      denoise_[g].ResetHistory();
    }
  }
  pending_reset_ = 0;
  gi_pixel::DenoiseView v;
  v.depth_slot = depth_[parity_].slot;
  v.normal_slot = normal_.slot;
  v.hit_slot = normal_.slot;   // the visibility's consumer (RT_DN_VIS) reads the share in the normal image's alpha and no hit image: the word is not read
  v.history_depth_slot = depth_[prev].texture ? depth_[prev].slot : depth_[parity_].slot;
  v.width = image_width_;
  v.height = image_height_;
  v.tan_x = tan_[0];
  v.tan_y = tan_[1];
  v.prev_tan_x = have_prev_ ? prev_tan_[0] : tan_[0];
  v.prev_tan_y = have_prev_ ? prev_tan_[1] : tan_[1];
  if (have_prev_) {
    gi_pixel::MotionRows(pose_, prev_pose_, v.motion);
  }
  bool all = true;
  bool read_history = false;
  const bool history_free = larecomp::settings::mcla_gpu_rt_lights_history_free.Get();
  if (sigma_requested_ && history_free != sigma_history_free_mode_) {
    ReleaseSigma();
    sigma_history_free_mode_ = history_free;
    sigma_eligible_ = sigma_submitted_ = 0;
  }
  auto& adapter = history_free ? sigma_history_free_ : sigma_[0].pass;
  if (sigma_requested_ && !adapter) {
    const auto mode = history_free ? NrdSigmaPass::Mode::kLocalHistoryFree : NrdSigmaPass::Mode::kLocal;
    adapter = std::make_unique<NrdSigmaPass>(*device_, *frames_, *passes_, mode);
  }
  bool nrd_available = sigma_requested_ && adapter && adapter->available() && !sigma_start_.unavailable();
  std::array<uint32_t, rt::kMaxImages> sigma_recorded{};
  const bool sigma_pending_before = sigma_work_.has_value();
  if (nrd_available) {
    for (uint32_t g = 0; g < groups_; ++g) {
      list->barriers(Stage::GRAPHICS_AND_COMPUTE, plume::RenderTextureBarrier(signal_[g].texture.get(), Layout::SHADER_READ));
      signal_[g].layout = Layout::SHADER_READ;
      result_[g] = &signal_[g];
    }
    bool start_failed = false, start_ready = false;
    all = RecordSigma(*list, false, &start_failed, &start_ready, &sigma_recorded);
    const auto attempt = start_failed ? denoiser::StartAttempt::kFailed : start_ready
        ? denoiser::StartAttempt::kReady : denoiser::StartAttempt::kNone;
    if (sigma_start_.Observe(attempt, image_width_, image_height_)) {
      REXLOG_WARN("{} local-shadow NRD unavailable for this session: three consecutive frames in which SIGMA, its distance pass or its record failed", kPrefix);
      ReleaseSigma();
      nrd_available = false;
      all = true;
    }
  }
  // The lights NRD did not finish this frame get the owned filter's image, as when NRD is absent: a frame never leaves a light without its mask.
  const uint32_t owned_groups = rt::OwnedGroups(sigma_requested_, nrd_available, groups_, rt::SigmaChannels(rows_.data(), light_count_), sigma_recorded);
  const bool use_owned = rt::UseOwnedLocal(sigma_requested_, nrd_available) || owned_groups != 0;
  const bool nrd_fell_short = nrd_available && !all && owned_groups != 0;
  if (nrd_fell_short) all = true;   // the owned filter's groups below say whether the frame is whole
  if (nrd_fell_short && !sigma_retry_logged_) {
    REXLOG_WARN("{} NRD did not complete all local shadows; the owned filter makes the lights it missed this frame and NRD is tried again", kPrefix);
    sigma_retry_logged_ = true;
  } else if (sigma_retry_logged_ && (!nrd_available || (all && !nrd_fell_short))) {
    REXLOG_INFO("{} local-shadow NRD retry ended", kPrefix);
    sigma_retry_logged_ = false;
  }
  for (uint32_t g = 0; g < groups_; ++g) {
    if ((owned_groups & (1u << g)) == 0) continue;
    v.signal_slot = signal_[g].slot;
    v.length = gi_pixel::AssumedLength(history_frames_);
    RtDenoise::Frame stage;
    stage.list = list;
    stage.signal = &signal_[g];
    stage.reads = {&depth_[parity_], &normal_, &depth_[prev], nullptr, nullptr, nullptr, nullptr, nullptr};
    stage.width = image_width_;
    stage.height = image_height_;
    stage.push = gi_pixel::MakePush(v);
    stage.push[rt_denoise::plain::kFrame] = uint32_t(in_.frame);   // the sample of the 8 bit average's random rounding (RT_DN_VIS)
    stage.patch = rt_denoise::plain::PatchFor();
    stage.history_valid = history_ok_;
    stage.iterations = rt_denoise::v2::VisibilityIterations(step_);
    if (check_ == rt::kCheckOff) result_[g] = denoise_[g].RecordV2(stage);
    if (result_[g]) {
      read_history = read_history || denoise_[g].last_history_read();
      continue;
    }
    stage.iterations = rt::DenoiseIterations(step_);
    const HostImage* accumulated = denoise_[g].RecordTemporal(stage);
    if (accumulated == nullptr) {
      all = false;
      continue;
    }
    read_history = read_history || denoise_[g].last_history_read();
    v.length = gi_pixel::AssumedLength(history_frames_ + (denoise_[g].last_history_read() ? 1u : 0u));
    stage.signal = const_cast<HostImage*>(accumulated);   // the class only reads it (RtDenoise::Frame holds non-const pointers for the images it moves to the read state)
    stage.push = gi_pixel::MakePush(v);
    stage.push[rt_denoise::plain::kFrame] = uint32_t(in_.frame);   // the sample of the 8 bit average's random rounding (RT_DN_VIS)
    result_[g] = denoise_[g].RecordSpatial(stage);
    all = all && result_[g] != nullptr;
  }
  history_frames_ = read_history ? std::min(history_frames_ + 1, 64u) : 0u;
  if (all && use_owned) {
    if (sigma_start_.unavailable() && sigma_work_) {
      sigma_work_->plan.try_nrd_after_vendor = false;
      sigma_work_->plan.otherwise = denoiser::Reason::kNrdUnavailable;
      sigma_work_->outcome.owned = true;
    } else if (rt::MarksThisFramesRecord(sigma_pending_before, sigma_work_.has_value())) {
      sigma_work_->outcome.owned = true;   // this frame's SIGMA fell short: the owned filter made the groups it lacked
    } else {
      RecordSigma(*list, true);
    }
  }
  if (sigma_requested_ && !CaptureDistance(frame_) && (mc::cinematic::CaptureVisualMask() & vis::Bit(vis::kLocalShadowHit))) {
    RecordDistance(*list, 0);
  }
  // The light pass's pixel stage reads the results (the denoiser's last pass made them readable by both stages), and the next frame's temporal stage the guides: the guides go to the read state of both stages
  // now, after the denoisers' own passes (a later compute-only barrier would take the pixel stage's state away on D3D12).
  const plume::RenderTextureBarrier reads[2] = {{depth_[parity_].texture.get(), Layout::SHADER_READ}, {normal_.texture.get(), Layout::SHADER_READ}};
  list->barriers(Stage::GRAPHICS_AND_COMPUTE, nullptr, 0, reads, 2);
  depth_[parity_].layout = normal_.layout = Layout::SHADER_READ;
  if (all) {
    rt::MaskInputs mi = MakeMaskInputs();
    for (uint32_t g = 0; g < groups_; ++g) {
      mi.result_slot[g] = result_[g]->slot;
    }
    masks_ = rt::MakeMaskFrame(mi);
  } else {
    masks_ = rt::MaskFrame{};
  }
  // This run is the next frame's history.
  have_prev_ = true;
  prev_frame_ = in_.frame;
  prev_pause_fx_ = in_.pause_fx;
  prev_pose_ = pose_;
  prev_tan_[0] = tan_[0];
  prev_tan_[1] = tan_[1];
  prev_size_[0] = image_width_;
  prev_size_[1] = image_height_;
  prev_step_ = step_;
  parity_ ^= 1u;
  ran_since_present_ = true;
  ++frames_run_;
  for (uint32_t i = 0; i < light_count_; ++i) {
    ++class_lights_[size_t(classes_[i])];
  }
  const uint32_t state = (light_count_ << 0) | (rays_ << 4) | (uint32_t(check_) << 8) | (uint32_t(view_) << 10) | (blue_ ? 1u << 12 : 0u) | (groups_ << 13) | (lamp_slot_ ? 1u << 15 : 0u) | (step_ << 16);
  if (!first_logged_ || state != last_state_) {
    first_logged_ = true;
    last_state_ = state;
    REXLOG_INFO("{} frame {}: the pass runs: {}x{} pixels (the occlusion's traced size), K {} ({} group(s) of three), {} light(s) have a ray ({} headlight, {} neon, {} street lamp, {} other), {} ray(s) a light, "
                "disc radius {}, {} noise, RtDenoise diffuse profile, {} iterations over 8 bit images, step {}; check {}, view {}, lamp slot {} (logged when it changes)",
                kPrefix, in_.frame, image_width_, image_height_, k_, groups_, light_count_, std::count(classes_.begin(), classes_.begin() + light_count_, rt::Class::kHeadlight),
                std::count(classes_.begin(), classes_.begin() + light_count_, rt::Class::kNeon), std::count(classes_.begin(), classes_.begin() + light_count_, rt::Class::kLamp),
                std::count(classes_.begin(), classes_.begin() + light_count_, rt::Class::kOther), rays_, radius_setting_ > 0.0 ? std::format("{:.2f} m", radius_setting_) : std::string("by class"),
                blue_ ? "blue" : "first versions'", rt::DenoiseIterations(step_), step_, check_, view_, lamp_slot_ ? "on" : "off");
  }
  // The counters, every interval: copied to the readback buffer (the next frame's first barrier takes the counters back to the storage state).
  if (in_.frame >= next_readback_ && !readback_busy_) {
    list->barriers(Stage::COPY, plume::RenderBufferBarrier(stats_.get(), plume::RenderBufferAccess::READ));
    list->copyBufferRegion(plume::RenderBufferReference(readback_.get(), 0), plume::RenderBufferReference(stats_.get(), 0), rt::kStatBytes);
    readback_busy_ = true;
    next_readback_ = in_.frame + rt::kReadbackEveryFrames;
    frames_->RetireAction([this, frame = in_.frame, generation = generation_] { ProcessReadback(frame, generation); });
  }
}

void RtLights::OnPresent() {
  FinishSigma();
  for (RtDenoise& d : denoise_) {
    d.OnPresent();   // the denoisers' frame boundary: a frame without a stage breaks the history, and the images go back after a spell
  }
  if (ran_since_present_) {
    idle_frames_ = 0;
  } else if (signal_[0].texture && !gfx_preset::retain_scene_resources.load(std::memory_order_relaxed) && ++idle_frames_ >= rt::kReleaseAfterFrames) {
    ReleaseImages();   // the setting turned off, the pause menu, a day: the images go back (made again on the next run)
    idle_frames_ = 0;
  }
  ran_since_present_ = false;
}

// ---------------------------------------------------------------------------
// the census
// ---------------------------------------------------------------------------

void RtLights::ProcessReadback(uint64_t frame, uint64_t generation) {
  readback_busy_ = false;
  if (generation != generation_ || !readback_) {
    return;
  }
  const void* mapped = readback_->map();
  if (!mapped) {
    REXLOG_ERROR("{} the counters' readback of frame {} could not be mapped", kPrefix, frame);
    return;
  }
  std::array<uint32_t, rt::kStatWords> words;
  std::memcpy(words.data(), mapped, sizeof(uint32_t) * rt::kStatWords);
  readback_->unmap();
  // The counters are never cleared: the interval's words are the difference to the last readback.
  if (!have_last_words_) {
    last_words_ = words;
    have_last_words_ = true;
    return;
  }
  std::array<uint32_t, rt::kStatWords> delta;
  for (uint32_t i = 0; i < rt::kStatWords; ++i) {
    delta[i] = words[i] - last_words_[i];
  }
  last_words_ = words;
  LogInterval(frame, delta);
}

void RtLights::LogInterval(uint64_t frame, const std::array<uint32_t, rt::kStatWords>& d) {
  const double pixels = double(d[rt::kStatPixels]);
  const double world = double(d[rt::kStatWorld]);
  const double rays = double(d[rt::kStatRays]);
  const double pairs = double(d[rt::kStatPairs]);
  REXLOG_INFO("{} frame {}: census of every {} th frame in the last {}: {} pixels, {:.1f}% are surfaces to judge, {:.1f}% of those are reached by a light, {:.2f} lights reach such a pixel, {} rays, {:.2f}% blocked by the "
              "city and {:.2f}% by a car, {:.2f}% of the (pixel, light) pairs are under half visible; lights held a channel in {} frames, {} lamps handed over for a ray",
              kPrefix, frame, rt::kStatsEvery, rt::kReadbackEveryFrames, d[rt::kStatPixels], pixels > 0.0 ? 100.0 * world / pixels : 0.0,
              world > 0.0 ? 100.0 * double(d[rt::kStatCovered]) / world : 0.0, double(d[rt::kStatCovered]) > 0.0 ? pairs / double(d[rt::kStatCovered]) : 0.0, d[rt::kStatRays],
              rays > 0.0 ? 100.0 * double(d[rt::kStatBlockedCity]) / rays : 0.0, rays > 0.0 ? 100.0 * double(d[rt::kStatBlockedCar]) / rays : 0.0, pairs > 0.0 ? 100.0 * double(d[rt::kStatBlockedPairs]) / pairs : 0.0,
              frames_run_, lamps_handed_);
  if (pass_timing_ && pass_timing_->enabled()) {
    REXLOG_INFO("{} frame {}: timings: rt lights {:.3f} ms, rt lights denoise {:.3f} ms a frame", kPrefix, frame, pass_timing_->LabelMsPerFrame("rt lights"), pass_timing_->LabelMsPerFrame("rt lights denoise"));
  }
}

std::string RtLights::CensusText() const {
  if (!ready_) {
    return {};
  }
  std::string why;
  for (uint32_t i = 1; i < uint32_t(rt::Why::kCount); ++i) {
    if (why_counts_[i] != 0) {
      why += std::format("{}{} {}", why.empty() ? "" : ", ", rt::WhyName(rt::Why(i)), why_counts_[i]);
    }
  }
  return std::format("; ray traced light visibility: {} frames ({} raw: Ray Reconstruction), lights with a channel by class (headlight {}, neon {}, lamp {}, other {}), {} lamps handed over, {:.1f} MiB held (mask {}x{}, step {}); frames without it: {}",
                     frames_run_, raw_frames_, class_lights_[0], class_lights_[1], class_lights_[2], class_lights_[3], lamps_handed_, double(HeldBytes()) / (1024.0 * 1024.0), image_width_, image_height_, step_,
                     why.empty() ? std::string("none") : why);
}

}  // namespace mcla::gpu

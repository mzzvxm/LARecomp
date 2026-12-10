// MCLA GPU renderer -- the probe field's per-pixel detail pass. See gi_pixel.h; the rules are gi_pixel_rules.h, the trace hlsl/gi_pixel_trace_cs.hlsl.

#include "gi_pixel.h"

#include "pbr_screen_switch.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "car_rt_scene.h"
#include "city_hit_scene.h"
#include "city_rt_scene.h"
#include "denoiser_readback.h"
#include "denoiser_reference.h"
#include "denoiser_bounce_guides.h"
#include "denoiser_replay_gpu.h"
#include "denoiser_setting.h"
#include "descriptors.h"
#include "device.h"
#include "frame.h"
#include "host_precache.h"
#include "host_shaders.h"
#include "nrd_bounce_live.h"
#include "pass_timing.h"
#include "ray_regen.h"
#include "ray_regen_plan.h"
#include "rt_denoise_v2_rules.h"
#include "rt_world_frame.h"
#include "mc_engine/cinematic/capture_mode.h"

namespace mcla::gpu {

namespace {

namespace rules = gi_pixel;

constexpr const char* kPrefix = "[gi pixel]";
constexpr plume::RenderBufferFlags kStorageFlags = plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS;
constexpr plume::RenderTextureFlags kImageFlags = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
constexpr uint32_t kReleaseAfterFrames = 120;       // images back after this many frames without a run (2 s at 60)
constexpr uint32_t kReadbackEveryFrames = 600;
constexpr uint32_t kStatsEvery = 10;                // a census frame: the counters are added to

using Layout = plume::RenderTextureLayout;
namespace Stage = plume::RenderBarrierStage;

denoiser_capture::Camera BounceCamera(const GiPixel::Inputs& in) {
  const auto& view = *in.camera;
  rgd::CameraInputs camera;
  std::memcpy(camera.right, view.right, sizeof camera.right);
  std::memcpy(camera.up, view.up, sizeof camera.up);
  std::memcpy(camera.forward, view.forward, sizeof camera.forward);
  std::memcpy(camera.position, view.position, sizeof camera.position);
  std::memcpy(camera.lin, view.lin, sizeof camera.lin);
  camera.tan_half_fov[0] = view.tan_x;
  camera.tan_half_fov[1] = view.tan_y;
  const auto matrices = rgd::BuildCamera(camera, true);
  denoiser_capture::Camera result;
  result.jitter = in.capture_jitter;
  std::ranges::copy(matrices.view, result.world_to_view.begin());
  std::ranges::copy(matrices.projection, result.view_to_clip.begin());
  for (size_t i = 0; i < 16; i += 4) result.view_to_clip[i + 2] = result.view_to_clip[i + 3] - result.view_to_clip[i + 2];
  return result;
}

}  // namespace

GiPixel::GiPixel() = default;
GiPixel::~GiPixel() = default;

const char* GiPixel::VariantName(uint32_t variant) { return variant == kVPlain ? "gi pixel trace" : "gi pixel trace ms"; }

// ---------------------------------------------------------------------------
// start and end
// ---------------------------------------------------------------------------

void GiPixel::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, PassTiming& pass_timing, GiField& field, CarRtScene& car_scene, CityRtScene& city_scene,
                         CityHitScene& hit_scene, RtWorldFrame& world) {
  device_ = &device;
  frames_ = &frames;
  heap_ = &heap;
  passes_ = &passes;
  pass_timing_ = &pass_timing;
  field_ = &field;
  car_scene_ = &car_scene;
  city_scene_ = &city_scene;
  hit_scene_ = &hit_scene;
  world_ = &world;
  ready_ = false;
  pipeline_failed_ = {};
  listed_ = {};
  const bool supported = field.available() && car_scene.ready() && city_scene.initialized() && CarRtSupported(device.capabilities(), ActiveBackend() == Backend::kVulkan, device.wave_ops());
  if (!supported) {
    passes.precache().Note("ray traced bounce light's per-pixel pass: not on this graphics card or backend (the probe field alone is the bounce light)", 0);
    return;
  }
  if (!MakeLayoutsAndShaders(car_scene)) {
    passes.precache().Note("ray traced bounce light's per-pixel pass: a layout or a shader could not be made (the probe field alone is the bounce light)", 0);
    return;
  }
  // THE DENOISER: RtDenoise instance 1 (the reflections' fallback is 0), the diffuse compile of the plain consumer's two stages.
  const HostShaderBlob spatial = RtDenoiseDiffuseShader(false);
  const HostShaderBlob temporal = RtDenoiseDiffuseShader(true);
  denoise_.Initialize(device, frames, heap, passes, /*instance=*/1, "gi pixel", RtDenoise::Blob{spatial.data, spatial.size, spatial.name}, RtDenoise::Blob{temporal.data, temporal.size, temporal.name});
  const auto v2_spatial = RtDenoiseV2DiffuseShader(false);
  const auto v2_temporal = RtDenoiseV2DiffuseShader(true);
  denoise_.InitializeV2({v2_spatial.data, v2_spatial.size, v2_spatial.name}, {v2_temporal.data, v2_temporal.size, v2_temporal.name});
  if (!denoise_.available()) {
    passes.precache().Note("ray traced bounce light's per-pixel pass: the denoiser could not be made (the probe field alone is the bounce light)", 0);
    return;
  }
  stats_ = device.CreateBuffer(plume::RenderBufferDesc::DefaultBuffer(rules::kStatBytes, kStorageFlags), "gi pixel counters");
  readback_ = device.CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(rules::kStatBytes), "gi pixel counters readback");
  if (!stats_ || !readback_) {
    passes.precache().Note("ray traced bounce light's per-pixel pass: the counters could not be made (the probe field alone is the bounce light)", 0);
    stats_.reset();
    readback_.reset();
    return;
  }
  ready_ = true;
  passes.precache().Note("ray traced bounce light's per-pixel pass: made when first wanted (ULTRA on a strong ray tracing card)", 0);
}

bool GiPixel::MakeLayoutsAndShaders(CarRtScene& scene) {
  // THE PASS SET: rows, storage images and counters (registers in gi_pixel_rules.h).
  pass_set_builder_.begin();
  rows_index_ = pass_set_builder_.addByteAddressBuffer(rules::kBindRows);
  signal_index_ = pass_set_builder_.addReadWriteTexture(rules::kBindSignal);
  depth_index_ = pass_set_builder_.addReadWriteTexture(rules::kBindDepth);
  normal_index_ = pass_set_builder_.addReadWriteTexture(rules::kBindNormal);
  hit_index_ = pass_set_builder_.addReadWriteTexture(rules::kBindHit);
  stats_index_ = pass_set_builder_.addReadWriteByteAddressBuffer(rules::kBindStats);
  direction_index_ = pass_set_builder_.addReadWriteTexture(rules::kBindDirection);
  pass_set_builder_.end();

  // The trace: the bindless textures (plain, and as multisampled planes), the samplers, the pass set, the ray tracing set, the push block.
  plume::RenderPipelineLayoutBuilder builder;
  builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
  const uint32_t texture_set = builder.addDescriptorSet(heap_->texture_set_builder());
  const uint32_t texture_ms_set = builder.addDescriptorSet(heap_->texture_set_builder());
  const uint32_t sampler_set = builder.addDescriptorSet(heap_->sampler_set_builder());
  const uint32_t pass_set = builder.addDescriptorSet(pass_set_builder_);
  const uint32_t scene_set = builder.addDescriptorSet(scene.SetDesc());
  builder.addPushConstant(0, rules::kPushSpace, sizeof(rules::Push), plume::RenderShaderStageFlag::COMPUTE);
  builder.end();
  if (texture_set != rules::kTextureSet || texture_ms_set != rules::kTextureMsSet || sampler_set != rules::kSamplerSet || pass_set != rules::kPassSet || scene_set != rules::kSceneSet) {
    REXLOG_ERROR("{} the trace layout's sets are not in the order the shader declares them", kPrefix);
    return false;
  }
  layout_ = device_->CreatePipelineLayout(builder, "gi pixel trace layout");
  if (!layout_) {
    return false;
  }
  for (uint32_t v = 0; v < kVariantCount; ++v) {
    const HostShaderBlob blob = GiPixelTraceShader(v == kVMs);
    shaders_[v] = passes_->CreateShader(blob.data, blob.size, blob.name);
    if (!shaders_[v]) {
      return false;
    }
  }
  return true;
}

void GiPixel::FinishCapture() {
  capture_spec_.reset();
  if (denoiser_capture_) {
    denoiser_capture_->Shutdown();
    denoiser_capture_.reset();
  }
}

void GiPixel::Shutdown() {
  reference_.reset();
  replay_.reset();
  FinishCapture();
  if (passes_) {
    passes_->precache().Stop();  // the host builder's functions name this object's layout and shaders: stop it first
  }
  denoise_.Shutdown();
  bounce_nrd_.reset();
  nrd_start_.Reset();
  regen_pass_.Shutdown();
  regen_initialized_ = regen_ran_ = false;
  regen_previous_ = {};
  // The GPU is idle: nothing is retired, the objects just go.
  for (Slot& s : slots_) {
    s = Slot{};
  }
  signal_ = HostImage{};
  for (HostImage& d : depth_) {
    d = HostImage{};
  }
  normal_ = HostImage{};
  hit_ = HostImage{};
  direction_ = HostImage{};
  stats_.reset();
  readback_.reset();
  readback_busy_ = false;
  for (auto& p : pipelines_) {
    p.reset();
  }
  for (auto& s : shaders_) {
    s.reset();
  }
  layout_.reset();
  ready_ = false;
  ++generation_;
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  passes_ = nullptr;
  pass_timing_ = nullptr;
  field_ = nullptr;
  car_scene_ = nullptr;
  city_scene_ = nullptr;
  hit_scene_ = nullptr;
  world_ = nullptr;
}

// ---------------------------------------------------------------------------
// the pipelines (made in the background the first time the pass is wanted: a frame never waits for a compile)
// ---------------------------------------------------------------------------

std::unique_ptr<plume::RenderPipeline> GiPixel::MakePipeline(uint32_t variant) {
  if (!layout_ || !shaders_[variant]) {
    return nullptr;
  }
  return device_->CreateComputePipeline(plume::RenderComputePipelineDesc(layout_.get(), shaders_[variant].get(), rules::kGroup, rules::kGroup, 1), VariantName(variant));
}

bool GiPixel::PipelineReady(uint32_t variant) {
  if (pipelines_[variant]) {
    return true;
  }
  if (pipeline_failed_[variant] || !passes_) {
    return false;
  }
  HostPrecache& precache = passes_->precache();
  const uint64_t key = HostPrecache::Key(HostPrecache::kGiPixel, variant);
  if (!listed_[variant]) {
    listed_[variant] = true;
    std::vector<HostPrecache::Item> items;
    items.push_back({key, VariantName(variant), [this, variant] { return MakePipeline(variant); }});
    precache.AddLive("ray traced bounce light's per-pixel pass", std::move(items));
    REXLOG_INFO("{} the pipeline '{}' is wanted: it is made in the background, and the pass starts from the frame it is done", kPrefix, VariantName(variant));
  }
  if (!precache.Ready(key)) {
    return false;
  }
  pipelines_[variant] = precache.Acquire(key, VariantName(variant), [this, variant] { return MakePipeline(variant); });
  if (!pipelines_[variant]) {
    pipeline_failed_[variant] = true;
    REXLOG_ERROR("{} the pipeline '{}' could not be made: no per-pixel pass this session (the probe field alone is the bounce light)", kPrefix, VariantName(variant));
  }
  return pipelines_[variant] != nullptr;
}

// ---------------------------------------------------------------------------
// the images and the sets
// ---------------------------------------------------------------------------

void GiPixel::RetireSets() {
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

void GiPixel::ReleaseImages() {
  if (bounce_nrd_) bounce_nrd_->Release();
  RetireSets();
  if (passes_) {
    if (signal_.texture) passes_->ReleaseImage(signal_);
    for (HostImage& d : depth_) {
      if (d.texture) passes_->ReleaseImage(d);
    }
    if (normal_.texture) passes_->ReleaseImage(normal_);
    if (hit_.texture) passes_->ReleaseImage(hit_);
    if (direction_.texture) passes_->ReleaseImage(direction_);
  }
  ++image_serial_;
  image_width_ = image_height_ = 0;
  have_prev_ = false;
  regen_previous_ = {};
  history_frames_ = 0;
  denoise_.ResetHistory();
}

bool GiPixel::EnsureImages(uint32_t width, uint32_t height) {
  if (signal_.texture && image_width_ == width && image_height_ == height) {
    return true;
  }
  ReleaseImages();
  bool ok = passes_->EnsureImage(signal_, width, height, plume::RenderFormat::R16G16B16A16_FLOAT, "gi pixel signal", kImageFlags) &&
            passes_->EnsureImage(depth_[0], width, height, plume::RenderFormat::R32_FLOAT, "gi pixel depth 0", kImageFlags) &&
            passes_->EnsureImage(depth_[1], width, height, plume::RenderFormat::R32_FLOAT, "gi pixel depth 1", kImageFlags) &&
            passes_->EnsureImage(normal_, width, height, plume::RenderFormat::R16G16B16A16_FLOAT, "gi pixel normal", kImageFlags) &&
            passes_->EnsureImage(hit_, width, height, plume::RenderFormat::R16G16_FLOAT, "gi pixel hit", kImageFlags);
  // the denoiser's guides name their images by 16 bit slots (rt_denoise_rules.h plain::)
  ok = ok && signal_.slot <= 0xFFFEu && depth_[0].slot <= 0xFFFEu && depth_[1].slot <= 0xFFFEu && normal_.slot <= 0xFFFEu && hit_.slot <= 0xFFFEu;
  if (!ok) {
    ReleaseImages();
    return false;
  }
  image_width_ = width;
  image_height_ = height;
  ++image_serial_;
  REXLOG_INFO("{} the pass's images: {}x{}, {:.1f} MiB (the signal, two depth guides, the view normal, the hit image; the denoiser's own four are counted by it)", kPrefix, width, height,
              double(uint64_t(width) * height * 28) / (1024.0 * 1024.0));
  return true;
}

void GiPixel::PrepareDirection(bool wanted) {
  if (wanted == bool(direction_.texture)) return;
  if (wanted && !passes_->EnsureImage(direction_, image_width_, image_height_, plume::RenderFormat::R16G16B16A16_FLOAT,
                                      "gi pixel sampled direction", kImageFlags)) return;
  RetireSets();
  if (!wanted) passes_->ReleaseImage(direction_);
}

bool GiPixel::EnsureSlot(uint32_t frame_slot) {
  Slot& s = slots_[frame_slot];
  if (!s.rows) {
    s.rows = device_->CreateBuffer(plume::RenderBufferDesc::UploadBuffer(rules::kBufferAlloc, plume::RenderBufferFlag::STORAGE), "gi pixel rows");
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
    // D3D12 sizes the set by this count.
    s.set[p] = device_->CreateDescriptorSet(pass_set_builder_, rules::kSetViews, 0, "gi pixel set");
    if (!s.set[p]) {
      return false;
    }
    s.set[p]->setBuffer(rows_index_, s.rows.get(), rules::kBufferAlloc);
    s.set[p]->setTexture(signal_index_, signal_.texture.get(), Layout::GENERAL, signal_.view.get());
    s.set[p]->setTexture(depth_index_, depth_[p].texture.get(), Layout::GENERAL, depth_[p].view.get());
    s.set[p]->setTexture(normal_index_, normal_.texture.get(), Layout::GENERAL, normal_.view.get());
    s.set[p]->setTexture(hit_index_, hit_.texture.get(), Layout::GENERAL, hit_.view.get());
    s.set[p]->setBuffer(stats_index_, stats_.get(), rules::kStatBytes);
    // An inactive direction binding names the signal UAV. The shader only writes u6 with a real direction image.
    const auto& direction = direction_.texture ? direction_ : signal_;
    s.set[p]->setTexture(direction_index_, direction.texture.get(), Layout::GENERAL, direction.view.get());
    s.set_key[p] = key;
  }
  return true;
}

uint64_t GiPixel::HeldBytes() const {
  uint64_t bytes = regen_pass_.HeldBytes();
  if (signal_.texture) {
    bytes += uint64_t(image_width_) * image_height_ * 28u;   // signal 8, two depth guides 8, normal 8, hit 4
  }
  if (direction_.texture) bytes += uint64_t(direction_.width) * direction_.height * 8u;
  bytes += denoise_.HeldBytes();
  for (const Slot& s : slots_) {
    bytes += s.rows ? rules::kBufferAlloc : 0u;
  }
  return bytes;
}

// ---------------------------------------------------------------------------
// the frame
// ---------------------------------------------------------------------------

bool GiPixel::Begin(const Inputs& in) {
  FinishRoute();
  plan_ = {};
  result_ = nullptr;
  replay_recording_ = false;
  replay_resize_ = false;
  frame_ = in.frame;
  // The guest can start a take between preparing and recording the trace.
  capture_spec_ = mc::cinematic::DenoiserInputCaptureSpec();
  if (!ready_ || !in.field || !in.rows || !in.camera || in.frame_slot >= kFramesInFlight) {
    return false;
  }
  in_ = in;
  namespace replay = denoiser_replay;
  const auto replay_spec = mc::cinematic::DenoiserReplaySpec();
  if (replay_ && replay_->spec() != replay_spec) {
    if (replay_->EndTake() || replay_spec) replay_.reset();
  }
  if (!replay_ && replay_spec) {
    const auto previous_route = last_route_ ? last_route_->used : std::nullopt;
    replay_ = std::make_unique<replay::Session>(*device_, *frames_, replay_spec, BackendName(), previous_route);
  }
  gi_pixel::Facts facts;
  facts.layout = in.field->layout;
  facts.field_present = in.field->FieldPresent();
  facts.debug = -1;
  facts.raw = in.raw;
  // The top level of this frame (the city alone, or with the cars) and the world's rows (the light, the camera, the lamps): both are made before the trigger reaches here (scene.cpp).
  const CarRtView& view = car_scene_->View();
  facts.scene_ok = view.scene_valid && view.set != nullptr;
  const RtWorldFrame::Current world = world_->current();
  const uint32_t needed = rt_world::kWorldValid | rt_world::kWorldCameraKnown | rt_world::kWorldLight;
  facts.world_ok = world_->Valid() && world.rows && (world.decoded.flags & needed) == needed && (world.rows[3] & rt_hit::kFrameShade) != 0;
  facts.hit_data_ok = hit_scene_->ready() && hit_scene_->stats().committed != 0;
  facts.planes_ok = in.depth_slot != gi::kNoSlot && in.normal_slot != gi::kNoSlot && in.albedo_slot != gi::kNoSlot && in.lin_slot != gi::kNoSlot && in.traced[0] != 0 && in.traced[1] != 0;
  facts.pipelines_ready = false;
  facts.resources_ok = true;
  // Decide stops at the first reason that applies: only when everything before the pipelines holds are they asked for (and listed, the denoiser's two stages included), then the images are made.
  facts.pipelines_ready = true;
  gi_pixel::Plan plan = gi_pixel::Decide(facts);
  if (plan.runs()) {
    const bool trace_ready = PipelineReady(in.multisampled ? kVMs : kVPlain);
    const bool spatial_ready = denoise_.SpatialReady();
    const bool temporal_ready = denoise_.TemporalReady();
    facts.pipelines_ready = trace_ready && spatial_ready && temporal_ready;
    plan = gi_pixel::Decide(facts);
  }
  if (plan.runs()) {
    // Keep the per-pixel pass at the selected trace size.
    const uint32_t width = rules::PixelExtent(in.traced[0], divisor_);
    const uint32_t height = rules::PixelExtent(in.traced[1], divisor_);
    if (replay_spec && replay_->observing()) {
      const auto& view = *in.camera;
      rgd::CameraInputs camera;
      std::memcpy(camera.right, view.right, sizeof camera.right);
      std::memcpy(camera.up, view.up, sizeof camera.up);
      std::memcpy(camera.forward, view.forward, sizeof camera.forward);
      std::memcpy(camera.position, view.position, sizeof camera.position);
      std::memcpy(camera.lin, view.lin, sizeof camera.lin);
      camera.tan_half_fov[0] = view.tan_x;
      camera.tan_half_fov[1] = view.tan_y;
      const auto matrices = rgd::BuildCamera(camera, true);
      replay::LiveFrame live{in.frame, {0, 0, in.render[0], in.render[1]}, {0, 0, width, height}, {},
                            {view.sun_dir[0], view.sun_dir[1], view.sun_dir[2]}, view.ambient, view.sun,
                            in.capture_exposure_bias,
                            divisor_ * ((in.traced[0] != in.render[0] || in.traced[1] != in.render[1]) ? 2u : 1u)};
      std::ranges::copy(matrices.view, live.camera.world_to_view.begin());
      std::ranges::copy(matrices.projection, live.camera.view_to_clip.begin());
      auto& projection = live.camera.view_to_clip;
      for (size_t i = 0; i < 16; i += 4) projection[i + 2] = projection[i + 3] - projection[i + 2];
      replay_recording_ = replay_->Prepare(live);
      if (!replay_recording_ && replay_->skips_input()) return false;
    }
    const bool feeding = replay_recording_ && replay_->feeds();
    if (replay_spec && !replay_->observing()) replay_->ReportEndOfInput();
    const bool replay_raw = feeding && replay_->route() == replay::Route::kRaw;
    SelectRoute(replay_raw);
    facts.raw = replay_raw || route_plan_.vendor_attempt == denoiser::Route::kRayReconstruction;
    if (feeding && signal_.texture && (image_width_ != width || image_height_ != height)) {
      REXLOG_INFO("[denoiser replay] retiring {}x{} bounce resources for {}x{}", image_width_, image_height_, width, height);
      replay_resize_ = true;
    }
    if (feeding != replay_feeding_ || (replay_recording_ && replay_->needs_new_history())) ReleaseImages();
    replay_feeding_ = feeding;
    facts.resources_ok = width <= 0xFFFFu && height <= 0xFFFFu && EnsureImages(width, height);
    if (facts.resources_ok) {
      PrepareDirection(route_plan_.try_nrd_after_vendor || capture_spec_);
      facts.resources_ok = EnsureSlot(in.frame_slot);
    }
    plan = gi_pixel::Decide(facts);
  }
  plan_ = plan;
  CountWhy(plan.why);
  if (!plan.runs()) {
    if (replay_recording_) replay_->Fail("could not prepare the live bounce route");
    return false;
  }
  rayregen::NoteTraced(rayregen::Site::kBounce, image_width_, image_height_);
  Slot& slot = slots_[in.frame_slot];

  // THE CAMERA and the history: the last run's pose and lens, valid when that run was the previous frame's at this size and the field did not cut.
  const gi_apply::Frame& cam = *in.camera;
  for (int a = 0; a < 3; ++a) {
    pose_.position[a] = double(cam.position[a]);
    pose_.right[a] = double(cam.right[a]);
    pose_.up[a] = double(cam.up[a]);
    pose_.forward[a] = double(cam.forward[a]);
  }
  tan_[0] = cam.tan_x;
  tan_[1] = cam.tan_y;
  const gi_field::MoveReport& move = field_->move();
  const bool cut = move.cut || move.relight;
  history_ok_ = have_prev_ && prev_frame_ + 1 == in.frame && prev_size_[0] == image_width_ && prev_size_[1] == image_height_ && !cut;
  if (replay_recording_ && (replay_->feeds() || replay_->resets())) {
    history_ok_ = have_prev_ && !replay_->resets();
    if (!history_ok_) have_prev_ = false;
  }
  if (!history_ok_) {
    denoise_.ResetHistory();
    history_frames_ = 0;
  }
  params_ = {};
  params_.depth_slot = depth_[parity_].slot;
  params_.normal_slot = normal_.slot;
  params_.width = image_width_;
  params_.height = image_height_;
  params_.divisor = divisor_;
  params_.raw = plan.raw;   // the apply weighs a raw frame's image by RawWeight (its alpha is no history length)
  stats_frame_ = in.frame % kStatsEvery == 0;

  // The apply buffer precedes the per-pixel rows. Vehicle lamps use the world frame's emitter buffer.
  uint32_t words[rules::kBufferAlloc / 4] = {};
  std::memcpy(words, in.rows->data(), sizeof(*in.rows));
  uint32_t* px = words + rules::kRowsOffsetBytes / 4;
  const uint32_t scale = (in.traced[0] != in.render[0] || in.traced[1] != in.render[1]) ? 2u : 1u;
  if (in.regen) {
    regen_now_ = {in.frame, image_width_, image_height_, in.render[0], in.render[1], divisor_ * scale};
    regen_motion_ = rgd::KeepBounceHistory(regen_previous_, regen_now_, cut);
  }
  px[0] = image_width_;
  px[1] = image_height_;
  px[2] = divisor_;
  px[3] = scale;
  px[4] = uint32_t(in.frame);
  px[5] = stats_frame_ ? rules::kFlagStats : 0u;
  px[6] = 0u;
  px[7] = in.multisampled ? 1u : 0u;
  const float pixel_angle = in.render[1] > 0 ? 2.0f * cam.tan_y / float(in.render[1]) * float(scale * divisor_) : 0.0f;
  px[8] = std::bit_cast<uint32_t>(rules::kReachM);
  px[9] = std::bit_cast<uint32_t>(in.field->bounce_weight);
  px[10] = 0u;
  px[11] = std::bit_cast<uint32_t>(pixel_angle);
  void* mapped = slot.rows->map();
  if (!mapped) {
    plan_.why = gi_pixel::Why::kResources;
    CountWhy(plan_.why);
    return false;
  }
  std::memcpy(mapped, words, rules::kBufferBytes);
  slot.rows->unmap();
  return true;
}

void GiPixel::RecordInputs(plume::RenderCommandList* list) {
  if (replay_recording_ && replay_->feeds()) {
    if (replay_->Upload(*list, {&signal_, &depth_[parity_], &normal_, &hit_})) {
      ran_frame_ = frame_;
      return;
    }
    RestoreLiveRoute();
  }
  RecordTrace(list);
}

void GiPixel::RestoreLiveRoute() {
  replay_recording_ = false;
  replay_feeding_ = false;
  SelectRoute(false);
  plan_.raw = params_.raw = route_plan_.vendor_attempt == denoiser::Route::kRayReconstruction;
  plan_.denoise = !plan_.raw;
  history_ok_ = have_prev_ = false;
  history_frames_ = 0;
  denoise_.ResetHistory();
}

void GiPixel::SelectRoute(bool replay_raw) {
  using namespace denoiser;
  denoiser::Inputs route;
  route.choice = ReadOverride().For(Site::kBounce);
  route.usable = true;
  route.replay_raw = replay_raw;
  if (!replay_recording_) {
    route.vendor = in_.raw ? Route::kRayReconstruction : in_.regen ? Route::kRayRegeneration : Route::kFallback;
    route.vendor_eligible = in_.raw || (in_.regen && !in_.multisampled);
  } else if (!replay_raw && replay_->feeds() && route.choice != Choice::kNrd) {
    // An owned replay excludes vendor work but allows the live NRD comparison.
    route.choice = Choice::kOwned;
  }
  const bool rr_raw = route.vendor == Route::kRayReconstruction && route.vendor_eligible;
  if (RequestsBounceNrd(route.choice, replay_recording_, rr_raw)) {
    if (!bounce_nrd_) bounce_nrd_ = std::make_unique<BounceNrdPass>(*device_, *frames_, *heap_, *passes_);
    route.has_adapter = true;
    route.component_ready = bounce_nrd_->available() && !nrd_start_.unavailable();
    route.guides_ready = true;
  } else if (bounce_nrd_) {
    bounce_nrd_->Release();
  }
  route_plan_ = Select(route);
  route_outcome_ = {};
}

void GiPixel::FinishRoute() {
  if (bounce_nrd_) bounce_nrd_->FinishRecording();
  using namespace denoiser;
  if (!route_work_) return;
  const auto status = *route_work_->work;
  if (status == FrameWorkStatus::kRecording || (!route_work_->present_seen && status != FrameWorkStatus::kDiscarded)) return;
  auto& work = *route_work_;
  work.outcome.submission = status == FrameWorkStatus::kDiscarded ? Submission::kDropped : Submission::kSubmitted;
  const Result result = Complete(work.plan, work.outcome);
  const Handoff handoff = HistoryChange(last_route_ ? last_route_->used : std::nullopt, result);
  if (handoff.restart_owned) have_prev_ = false;
  if (!last_route_ || result.wanted != last_route_->wanted || result.used != last_route_->used || result.reason != last_route_->reason) {
    REXLOG_INFO("[denoiser] bounce frame {} wanted {} used {} reason {} handoff {}", work.frame,
                Name(result.wanted), result.used ? Name(*result.used) : "none", Name(result.reason), handoff.changed);
  }
  if (result.used) last_route_ = result;
  route_work_.reset();
}

void GiPixel::RecordTrace(plume::RenderCommandList* list) {
  if (!plan_.runs() || !list) {
    return;
  }
  Slot& slot = slots_[in_.frame_slot];
  plume::RenderPipeline* trace = pipelines_[in_.multisampled ? kVMs : kVPlain].get();
  const CarRtView& view = car_scene_->View();
  if (!trace || !view.set) {
    plan_.why = gi_pixel::Why::kPipelines;
    return;
  }
  if (reference_ && denoiser_reference::Active()) reference_->BindLiveProbes(*slot.rows, in_.frame);
  const plume::RenderTextureBarrier writes[] = {
      {signal_.texture.get(), Layout::GENERAL}, {depth_[parity_].texture.get(), Layout::GENERAL},
      {normal_.texture.get(), Layout::GENERAL}, {hit_.texture.get(), Layout::GENERAL},
      {direction_.texture.get(), Layout::GENERAL}};
  const plume::RenderBufferBarrier buffers[1] = {{stats_.get(), plume::RenderBufferAccess::READ | plume::RenderBufferAccess::WRITE}};
  list->barriers(Stage::COMPUTE, buffers, 1, writes, direction_.texture ? 5 : 4);
  signal_.layout = normal_.layout = hit_.layout = depth_[parity_].layout = Layout::GENERAL;
  if (direction_.texture) direction_.layout = Layout::GENERAL;
  rules::Push push = {};
  push.slots[0] = in_.depth_slot;
  push.slots[1] = in_.normal_slot;
  push.slots[2] = in_.albedo_slot;
  push.slots[3] = in_.lin_slot;
  push.info[0] = direction_.texture != nullptr;
  push.info[2] = in_.sample0;
  list->setComputePipelineLayout(layout_.get());
  list->setComputeDescriptorSet(heap_->texture_set(), rules::kTextureSet);
  list->setComputeDescriptorSet(heap_->texture_set(), rules::kTextureMsSet);
  list->setComputeDescriptorSet(heap_->sampler_set(), rules::kSamplerSet);
  list->setComputeDescriptorSet(slot.set[parity_].get(), rules::kPassSet);
  list->setComputeDescriptorSet(view.set, rules::kSceneSet);
  list->setPipeline(trace);
  list->setComputePushConstants(0, &push, 0, sizeof(push));
  list->dispatch(rules::Groups(image_width_), rules::Groups(image_height_), 1);
  ran_frame_ = frame_;
  if (denoiser_reference::Active()) {
    if (!reference_) reference_ = std::make_unique<denoiser_reference::Pass>(*device_, *frames_, *heap_, *passes_, *car_scene_);
    reference_->Record(*list, in_, push, image_width_, image_height_, signal_, *field_, *world_, *hit_scene_, *slot.rows);
  }
  if (capture_spec_) RecordCapture(*list);
}

void GiPixel::RecordCapture(plume::RenderCommandList& list) {
  namespace dc = denoiser_capture;
  if (!denoiser_capture_) denoiser_capture_ = std::make_unique<dc::Readback>(*device_, *frames_);
  if (!denoiser_capture_->Active(capture_spec_)) return;

  // These declarations describe the trace's storage writes, including its
  // probe fallback on a miss and its explicit zero-depth excluded pixels.
  using namespace std::string_view_literals;
  static constexpr std::array rgb_a{"R"sv, "G"sv, "B"sv, "A"sv};
  static constexpr std::array rgb_units{"scene_linear"sv, "scene_linear"sv, "scene_linear"sv, "1"sv};
  static constexpr std::array no_axes{"none"sv, "none"sv, "none"sv, "none"sv};
  static constexpr std::array z{"Z"sv}, metres{"m"sv}, axis{"view_axis"sv};
  static constexpr std::array normal{"NX"sv, "NY"sv, "NZ"sv, "roughness"sv};
  static constexpr std::array normal_units{"1"sv, "1"sv, "1"sv, "1"sv};
  static constexpr std::array normal_axes{"view"sv, "view"sv, "view"sv, "none"sv};
  static constexpr std::array hit{"distance"sv, "validity"sv}, hit_units{"m"sv, "1"sv},
      hit_axes{"ray"sv, "none"sv};
  static constexpr auto traced = "bounce.view_depth Z > 0; trace skips sky, vehicle-marked pixels and excluded surfaces"sv;
  static constexpr std::array direction{"X"sv, "Y"sv, "Z"sv, "source"sv};
  static constexpr std::array direction_axes{"world"sv, "world"sv, "world"sv, "none"sv};
  static constexpr std::array<dc::PlaneType, 5> types{{
      {"bounce.signal", "f16", 8, rgb_a, rgb_units, no_axes,
       "pre-exposure diffuse irradiance term, multiplied by receiver albedo later; A is zero; miss uses the probe field",
       traced},
      {"bounce.view_depth", "f32", 4, z, metres, axis, "positive_ahead; linear distance along the camera forward axis",
       "zero means not traced; positive for both hits and misses"},
      {"bounce.view_normal", "f16", 8, normal, normal_units, normal_axes,
       "right/up/forward; signed unit view-space normal facing the camera; roughness is one", traced},
      {"bounce.hit", "f16", 4, hit, hit_units, hit_axes,
       "ray length from the offset trace origin; 4096 is the probe fallback (miss or unusable hit); zero on skip",
       "validity 1 means traced, including fallback; validity 0 means skipped"},
      {"bounce.sample_direction", "f16", 8, direction, normal_units, direction_axes,
       "unit cosine-weighted ray direction; source 1 is a shaded hit and -1 is probe fallback", traced},
  }};
  const dc::Rect grid{0, 0, image_width_, image_height_};
  dc::Effect effect;
  effect.id = "bounce";
  effect.route = "per_pixel_trace";
  effect.resource = effect.valid = grid;
  effect.sampling_pattern = "cosine_r2";
  effect.ray_seed = uint32_t(in_.frame) & 0xffffu;
  effect.trace_divisor = divisor_ * ((in_.traced[0] != in_.render[0] || in_.traced[1] != in_.render[1]) ? 2u : 1u);
  effect.dispatch = frame_;
  if (have_prev_) effect.previous_dispatch = prev_frame_;
  if (!history_ok_) {
    const auto& move = field_->move();
    if (!have_prev_) effect.reset_reason = "first_dispatch";
    else if (move.cut) effect.reset_reason = "camera_cut";
    else if (move.relight) effect.reset_reason = "relight";
    else if (prev_size_[0] != image_width_ || prev_size_[1] != image_height_) effect.reset_reason = "resize";
    else effect.reset_reason = "dispatch_gap";
  }
  for (const auto& type : types) effect.planes.push_back({&type, grid, grid});

  const gi_apply::Frame& view = *in_.camera;
  dc::Frame frame;
  frame.id = frame_;
  frame.render = {0, 0, in_.render[0], in_.render[1]};
  frame.sun_direction = std::array{view.sun_dir[0], view.sun_dir[1], view.sun_dir[2]};
  frame.ambient_luma = view.ambient;
  frame.sun_luma = view.sun;
  frame.exposure_bias = in_.capture_exposure_bias;
  frame.camera = BounceCamera(in_);
  const std::array<const HostImage*, 5> images{&signal_, &depth_[parity_], &normal_, &hit_, &direction_};
  auto guide_view = dc::MakeBounceGuideView(*frame.camera, view.position, frame.render, grid,
                                           effect.trace_divisor);
  denoiser_capture_->RecordBounce(list, std::move(frame), std::move(effect), images, guide_view);
}

void GiPixel::RecordDenoise(plume::RenderCommandList* list) {
  if (!plan_.runs() || !list || ran_frame_ != frame_) {
    return;
  }
  Slot& slot = slots_[in_.frame_slot];
  const uint32_t prev = parity_ ^ 1u;
  bool filter_recorded = false;
  bool nrd_attempted = false;
  if (!replay_recording_ && in_.regen && !plan_.raw && !in_.multisampled &&
      route_plan_.vendor_attempt == denoiser::Route::kRayRegeneration) {
    result_ = RecordRegen(list);
  }
  const bool regen_ok = result_ != nullptr;
  if (!regen_ok && !plan_.raw && route_plan_.try_nrd_after_vendor) {
    nrd_attempted = true;
    namespace dc = denoiser_capture;
    using denoiser_history::Cause;
    const auto& view = *in_.camera;
    const uint32_t stride = in_.render[0] == in_.traced[0] && in_.render[1] == in_.traced[1] ? 1u : 2u;
    const auto guide = dc::MakeBounceGuideView(BounceCamera(in_), view.position,
        {0, 0, in_.render[0], in_.render[1]}, {0, 0, image_width_, image_height_}, stride);
    const auto& move = field_->move();
    const Cause reset = (move.cut ? Cause::kCameraCut : Cause::kNone) |
                        (move.relight ? Cause::kRelight : Cause::kNone);
    denoiser::StartAttempt start = denoiser::StartAttempt::kNone;
    result_ = bounce_nrd_->Record(*list, {guide, view, signal_, direction_, hit_, depth_[parity_], normal_,
        in_.render[0], in_.render[1], in_.depth_slot, in_.normal_slot, in_.albedo_slot, in_.lin_slot,
        stride, in_.sample0, in_.multisampled, in_.frame, reset}, &start);
    if (nrd_start_.Observe(start, image_width_, image_height_)) {
      REXLOG_WARN("[denoiser] bounce NRD unavailable for this session: three consecutive failures preparing its inputs or pipelines");
      route_plan_.try_nrd_after_vendor = false;
      route_plan_.otherwise = denoiser::Reason::kNrdUnavailable;
      bounce_nrd_->Release();
    }
    route_outcome_.nrd = result_ ? denoiser::NrdResult::kRecorded : start == denoiser::StartAttempt::kFailed
        ? denoiser::NrdResult::kStartFailed : denoiser::NrdResult::kRecordFailed;
    nrd_attempts_.Observe(result_ != nullptr);
    if (!result_) {
      const auto reason = route_outcome_.nrd == denoiser::NrdResult::kStartFailed
          ? denoiser::Reason::kNrdStartFailed : denoiser::Reason::kNrdRecordFailed;
      REXLOG_INFO("[denoiser] bounce frame {} wanted {} used fallback reason {} handoff false", frame_,
                  denoiser::Name(route_plan_.wanted), denoiser::Name(reason));
    }
  }
  const bool nrd_ok = result_ && !regen_ok;
  const bool nrd_requested = route_plan_.wanted == denoiser::Route::kNrd || route_plan_.try_nrd_after_vendor;
  const bool nrd_available = bounce_nrd_ && bounce_nrd_->available() && !nrd_start_.unavailable();
  const bool retry_nrd = !regen_ok && rules::RetryNrdBounce(nrd_requested, nrd_available, nrd_ok, replay_recording_);
  if (retry_nrd && !nrd_retry_logged_) {
    REXLOG_WARN("[denoiser] bounce NRD did not record; the probe field remains visible and NRD will retry");
    nrd_retry_logged_ = true;
  } else if (!retry_nrd && nrd_retry_logged_) {
    REXLOG_INFO("[denoiser] bounce NRD retry ended");
    nrd_retry_logged_ = false;
  }
  if (regen_ok) {
    params_.raw = true;  // Use the original traced-depth mask. AMD alpha is hit distance, not history length.
  } else if (nrd_ok) {
    params_.resolved = true;
    params_.width = in_.render[0];
    params_.height = in_.render[1];
  } else if (rules::UseOwnedBounce(plan_.denoise, nrd_requested, nrd_available, nrd_ok, replay_recording_)) {
    rules::DenoiseView v;
    v.signal_slot = signal_.slot;
    v.depth_slot = depth_[parity_].slot;
    v.normal_slot = normal_.slot;
    v.hit_slot = hit_.slot;
    v.history_depth_slot = depth_[prev].texture ? depth_[prev].slot : depth_[parity_].slot;
    v.width = image_width_;
    v.height = image_height_;
    v.tan_x = tan_[0];
    v.tan_y = tan_[1];
    v.prev_tan_x = have_prev_ ? prev_tan_[0] : tan_[0];
    v.prev_tan_y = have_prev_ ? prev_tan_[1] : tan_[1];
    if (have_prev_) {
      rules::MotionRows(pose_, prev_pose_, v.motion);
    }
    v.length = rules::AssumedLength(history_frames_);
    RtDenoise::Frame stage;
    stage.list = list;
    stage.signal = &signal_;
    stage.reads = {&depth_[parity_], &normal_, &hit_, &depth_[prev], nullptr, nullptr, nullptr, nullptr};
    stage.width = image_width_;
    stage.height = image_height_;
    stage.push = rules::MakePush(v);
    stage.patch = rt_denoise::plain::PatchFor();
    stage.history_valid = history_ok_ && (!last_route_ || last_route_->used != denoiser::Route::kNrd);
    stage.iterations = rt_denoise::v2::kDiffuseIterations;
    result_ = denoise_.RecordV2(stage);
    filter_recorded = result_ != nullptr;
    if (!result_ && replay_recording_) {
      replay_->Fail("the shipping owned bounce filter did not record");
      if (replay_->feeds()) {
        RestoreLiveRoute();
        ran_frame_ = ~uint64_t(0);
        RecordTrace(list);
        RecordDenoise(list);
        return;
      }
      replay_recording_ = false;
    }
    if (!result_) {
      stage.iterations = rules::CellFor(gi::Rung::kStrong, gi::Level::kUltra).denoise_iterations;
      const HostImage* accumulated = denoise_.RecordTemporal(stage);
      if (accumulated) {
        history_frames_ = denoise_.last_history_read() ? std::min(history_frames_ + 1, 64u) : 0u;
        v.length = rules::AssumedLength(history_frames_);
        stage.signal = const_cast<HostImage*>(accumulated);   // the class only reads it (RtDenoise::Frame holds non-const pointers for the images it moves to the read state)
        stage.push = rules::MakePush(v);
        result_ = denoise_.RecordSpatial(stage);
      }
    }
  } else if (plan_.raw) {
    // A RAW frame (Ray Reconstruction takes it and is the denoiser): neither stage runs. The apply reads the 1 spp signal itself, and the guide pass reads the hit distance image (as the last choice of its
    // hit distance input): both go to the read state of the stages that read them (the pixel stage, the guide pass's compute stage).
    result_ = &signal_;
    const plume::RenderTextureBarrier raw_reads[2] = {{signal_.texture.get(), Layout::SHADER_READ}, {hit_.texture.get(), Layout::SHADER_READ}};
    list->barriers(Stage::GRAPHICS_AND_COMPUTE, nullptr, 0, raw_reads, 2);
    signal_.layout = hit_.layout = Layout::SHADER_READ;
  }
  // The apply's pixel stage reads the result (the denoiser's last pass made it readable by both stages) and the guides of a reduced image: the guides are moved to the read state of both stages now, after the
  // denoiser's own passes (a later compute-only barrier would take the pixel stage's state away on D3D12).
  const plume::RenderTextureBarrier reads[2] = {{depth_[parity_].texture.get(), Layout::SHADER_READ}, {normal_.texture.get(), Layout::SHADER_READ}};
  list->barriers(Stage::GRAPHICS_AND_COMPUTE, nullptr, 0, reads, 2);
  depth_[parity_].layout = normal_.layout = Layout::SHADER_READ;
  route_outcome_.owned = result_ && !plan_.raw && !regen_ok && !nrd_ok;
  route_outcome_.raw = result_ && plan_.raw;
  if (regen_ok) route_outcome_.vendor = denoiser::VendorResult::kAccepted;
  if (nrd_attempted && !result_ && !route_work_) {
    if (auto work = frames_->TrackWork()) route_work_ = RouteWork{frame_, route_plan_, route_outcome_, std::move(work)};
  }
  if (replay_recording_ && result_) {
    replay_->Filtered(*list, *result_, {&signal_, &depth_[parity_], &normal_, &hit_},
                      plan_.raw ? denoiser_replay::Route::kRaw : denoiser_replay::Route::kOwned,
                      filter_recorded, filter_recorded && denoise_.last_history_read(), route_plan_, route_outcome_);
    if (replay_resize_) {
      frames_->RetireAction([work = frames_->TrackWork()] {
        if (FrameWorkCompleted(work)) REXLOG_INFO("[denoiser replay] replaced bounce resources retired after the fence");
      });
    }
  }
  // This run is the next frame's history, unless it was a raw one: the denoiser's own history image was not written in it, so the next frame (raw or plain) starts the denoiser again.
  have_prev_ = rules::KeepsHistory(plan_.raw) && !regen_ok && !retry_nrd;
  regen_previous_ = regen_ok ? regen_now_ : rgd::BounceHistoryKey{};
  regen_ran_ |= regen_ok;
  prev_frame_ = in_.frame;
  prev_pose_ = pose_;
  prev_tan_[0] = tan_[0];
  prev_tan_[1] = tan_[1];
  prev_size_[0] = image_width_;
  prev_size_[1] = image_height_;
  parity_ ^= 1u;
  ran_since_present_ = true;
  ++frames_run_;
  frames_raw_ += plan_.raw ? 1u : 0u;
  if (!first_logged_) {
    first_logged_ = true;
    REXLOG_INFO("{} {}", kPrefix, rules::FirstLine(uint32_t(in_.frame), image_width_, image_height_, divisor_, world_ != nullptr ? world_->current().decoded.emitter_count : 0u, rules::kReachM));
  }
  if (plan_.raw != raw_logged_) {
    raw_logged_ = plan_.raw;
    REXLOG_INFO("{} frame {}: {} (logged when it changes)", kPrefix, in_.frame, rules::RawLine(plan_.raw));
  }
  // The counters, every interval: copied to the readback buffer (the next frame's first barrier takes the counters back to the storage state).
  if ((!replay_recording_ || !replay_->feeds()) && in_.frame >= next_readback_ && !readback_busy_) {
    list->barriers(Stage::COPY, plume::RenderBufferBarrier(stats_.get(), plume::RenderBufferAccess::READ));
    list->copyBufferRegion(plume::RenderBufferReference(readback_.get(), 0), plume::RenderBufferReference(stats_.get(), 0), rules::kStatBytes);
    readback_busy_ = true;
    next_readback_ = in_.frame + kReadbackEveryFrames;
    frames_->RetireAction([this, frame = in_.frame, generation = generation_] { ProcessReadback(frame, generation); });
  }
}

void GiPixel::ReplayResolveBegin(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                                 Layout layout, uint32_t width, uint32_t height, uint32_t samples) {
  if (replay_recording_) replay_->ResolveBegin(list, texture, format, layout, width, height, samples);
}

void GiPixel::ReplayResolveEnd(plume::RenderCommandList& list) {
  if (replay_recording_) replay_->ResolveEnd(list);
  if (result_ && ran_frame_ == frame_ && !route_work_) {
    if (auto work = frames_->TrackWork()) route_work_ = RouteWork{frame_, route_plan_, route_outcome_, std::move(work)};
  }
}

void GiPixel::ReferenceApplyBegin(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                                  Layout layout, uint32_t width, uint32_t height, uint32_t scale, uint32_t samples, bool composite) {
  if (reference_ && denoiser_reference::Active()) reference_->BeginApply(list, texture, format, layout, width, height, scale, samples, frame_, composite);
}

void GiPixel::ReferenceApplyEnd(plume::RenderCommandList& list) {
  if (reference_ && denoiser_reference::Active()) reference_->EndApply(list, route_plan_, route_outcome_);
}

const HostImage* GiPixel::RecordRegen(plume::RenderCommandList* list) {
  constexpr auto site = rayregen::Site::kBounce;
  constexpr auto signal = rayregen::Signal::kIndirectDiffuse;
  constexpr uint32_t flags = rayregen::FlagOf(signal);
  if (!list || !device_ || !frames_ || !heap_ || !passes_ || !pass_timing_ || !in_.camera ||
      in_.material_slot == gi::kNoSlot || !rayregen::Instance().Ready(flags, image_width_, image_height_, site)) {
    return nullptr;
  }
  if (!regen_initialized_) {
    regen_pass_.Initialize(*device_, *frames_, *heap_, *passes_, *pass_timing_, site);
    regen_initialized_ = true;
  }
  rgd::BouncePush push{};
  push.signal = signal_.slot;
  push.depth = depth_[parity_].slot;
  push.hit = hit_.slot;
  push.normal = in_.normal_slot;
  push.albedo = in_.albedo_slot;
  push.material = in_.material_slot;
  push.width = image_width_;
  push.height = image_height_;
  push.render_width = in_.render[0];
  push.render_height = in_.render[1];
  push.step = regen_now_.step;
  push.depth_sign = rgd::DepthSign();
  push.tan_x = tan_[0];
  push.tan_y = tan_[1];
  push.prev_tan_x = prev_tan_[0];
  push.prev_tan_y = prev_tan_[1];
  push.jitter[0] = in_.jitter[0];
  push.jitter[1] = in_.jitter[1];
  push.have_motion = regen_motion_;
  push.pbr = pbr_screen::Enabled();
  if (regen_motion_) rules::MotionRows(pose_, prev_pose_, push.motion);
  // and check half-size jitter and the material boundaries on RX 9000.
  if (!regen_pass_.RecordBounce(list, push, signal_, depth_[parity_], hit_)) return nullptr;
  const HostImage& denoised = regen_pass_.image(rgd::Image::kDenoised);
  if (!denoised.texture || denoised.slot > 0xFFFEu) return nullptr;

  rgd::CameraInputs camera;
  for (uint32_t a = 0; a < 3; ++a) {
    camera.right[a] = float(pose_.right[a]);
    camera.up[a] = float(pose_.up[a]);
    camera.forward[a] = float(pose_.forward[a]);
    camera.position[a] = float(pose_.position[a]);
  }
  std::memcpy(camera.lin, in_.camera->lin, sizeof(camera.lin));
  std::memcpy(camera.motion, push.motion, sizeof(camera.motion));
  camera.tan_half_fov[0] = tan_[0];
  camera.tan_half_fov[1] = tan_[1];
  camera.near_plane = in_.near_plane;
  camera.far_plane = in_.far_plane;
  camera.have_motion = regen_motion_;
  const auto matrices = rgd::BuildCamera(camera);
  rayregen::DispatchFrame frame;
  frame.game_frame = in_.frame;
  frame.force_reset = !regen_motion_;
  frame.render_size[0] = image_width_;
  frame.render_size[1] = image_height_;
  frame.linear_depth = regen_pass_.Tagged(rgd::Image::kDepth);
  frame.motion = regen_pass_.Tagged(rgd::Image::kMotion);
  frame.normals = regen_pass_.Tagged(rgd::Image::kNormals);
  frame.diffuse_albedo = regen_pass_.Tagged(rgd::Image::kAlbedo);
  frame.signals[size_t(signal)] = {regen_pass_.Tagged(rgd::Image::kSignal), regen_pass_.Tagged(rgd::Image::kDenoised)};
  frame.dispatch_signals = flags;
  frame.jitter[0] = rgd::JitterAtSize(in_.jitter[0], in_.render[0], image_width_);
  frame.jitter[1] = rgd::JitterAtSize(in_.jitter[1], in_.render[1], image_height_);
  std::memcpy(frame.camera_position_delta, matrices.position_delta, sizeof(frame.camera_position_delta));
  std::memcpy(frame.view, matrices.view, sizeof(frame.view));
  std::memcpy(frame.projection, matrices.projection, sizeof(frame.projection));
  frame.depth_bounds = matrices.bounds;
  pass_timing_->Mark(list, "ray regen bounce denoise");
  regen_pass_.PrepareDenoised(list);
  const bool dispatched = rayregen::Instance().Dispatch(list, frame, site);
  pass_timing_->Mark(list, "rt gi denoise");
  if (!dispatched) return nullptr;
  regen_pass_.ReadDenoised(list);
  return &denoised;
}

bool GiPixel::Publish(gi::GiFrame* frame) const {
  if (!frame || !result_ || !result_->texture || result_->slot > 0xFFFEu || !plan_.runs() || ran_frame_ != frame_) {
    return false;
  }
  frame->slot[gi::kPixelIrradiance] = result_->slot;
  frame->valid |= gi::ProductBit(gi::kPixelIrradiance);
  frame->pixel = params_;
  return true;
}

// The signal and the hit distance image of a frame the pass ran RAW (Ray Reconstruction took it): the apply reads the signal through Publish's slot, the guide pass the hit image through GiApply::RawHitImage.
GiPixel::RawOutput GiPixel::raw_output() const {
  RawOutput out;
  if (plan_.runs() && plan_.raw && ran_frame_ == frame_) {
    out.valid = true;
    out.frame = frame_;
    out.signal = &signal_;
    out.hit = &hit_;
    out.width = image_width_;
    out.height = image_height_;
  }
  return out;
}

void GiPixel::CapturePresent(uint64_t capture_tag, Device& device, FrameRing& frames) {
  if (replay_) replay_->Present(capture_tag);
  if (denoiser_reference::Active() && !reference_ && heap_ && passes_ && car_scene_) {
    reference_ = std::make_unique<denoiser_reference::Pass>(device, frames, *heap_, *passes_, *car_scene_);
  }
  if (reference_) {
    if (replay_feeding_ || (denoiser_reference::Active() && denoiser_reference::ReplayFeeding())) {
      denoiser_reference::RefuseReplay();
    }
    reference_->Present(capture_tag);
  }
  if (denoiser_capture_ || mc::cinematic::DenoiserInputCaptureActive()) {
    const auto spec = mc::cinematic::DenoiserInputCaptureSpec();
    if (!denoiser_capture_ && spec) {
      denoiser_capture_ = std::make_unique<denoiser_capture::Readback>(device, frames);
    }
    if (denoiser_capture_) {
      denoiser_capture_->Present(capture_tag, spec);
      if (!spec && denoiser_capture_->Idle()) denoiser_capture_.reset();
    }
  }
}

void GiPixel::OnPresent(bool used_rr) {
  if (route_work_ && !route_work_->present_seen) {
    if (route_work_->plan.vendor_attempt == denoiser::Route::kRayReconstruction && route_work_->outcome.raw) {
      route_work_->outcome.vendor = used_rr ? denoiser::VendorResult::kAccepted : denoiser::VendorResult::kRawComposed;
    }
    route_work_->present_seen = true;
  }
  FinishRoute();
  if (regen_initialized_) regen_pass_.OnFrame(regen_ran_);
  regen_ran_ = false;
  if (ran_since_present_) {
    idle_frames_ = 0;
  } else if (signal_.texture && ++idle_frames_ >= kReleaseAfterFrames) {
    ReleaseImages();   // ULTRA turned down, the pause menu, the garage: the images go back (made again on the next run)
    idle_frames_ = 0;
  }
  ran_since_present_ = false;
}

// ---------------------------------------------------------------------------
// the census
// ---------------------------------------------------------------------------

void GiPixel::ProcessReadback(uint64_t frame, uint64_t generation) {
  readback_busy_ = false;
  if (generation != generation_ || !readback_) {
    return;
  }
  const void* mapped = readback_->map();
  if (!mapped) {
    REXLOG_ERROR("{} the counters' readback of frame {} could not be mapped", kPrefix, frame);
    return;
  }
  std::array<uint32_t, rules::kStatWords> words;
  std::memcpy(words.data(), mapped, sizeof(uint32_t) * rules::kStatWords);
  readback_->unmap();
  // The counters are never cleared: the interval's words are the difference to the last readback.
  if (!have_last_words_) {
    last_words_ = words;
    have_last_words_ = true;
    return;
  }
  std::array<uint32_t, rules::kStatWords> delta;
  for (uint32_t i = 0; i < rules::kStatWords; ++i) {
    delta[i] = words[i] - last_words_[i];
  }
  last_words_ = words;
  LogInterval(frame, delta, kReadbackEveryFrames);
}

void GiPixel::LogInterval(uint64_t frame, const std::array<uint32_t, rules::kStatWords>& d, uint32_t frames) {
  const double traced = double(d[rules::kStatPixels]);
  const auto share = [&](uint32_t word) { return traced > 0.0 ? 100.0 * double(d[word]) / traced : 0.0; };
  REXLOG_INFO("{} frame {}: census of every {} th frame in the last {}: {} pixels traced ({:.1f}% hit the city, {:.1f}% a car, {:.1f}% found nothing within {:.0f} m, {} hits without data), {} pixels left alone",
              kPrefix, frame, kStatsEvery, frames, d[rules::kStatPixels], share(rules::kStatHits), share(rules::kStatCarHits), share(rules::kStatMisses), double(rules::kReachM), d[rules::kStatNoData],
              d[rules::kStatSkipped]);
  if (pass_timing_ && pass_timing_->enabled()) {
    REXLOG_INFO("{} frame {}: timings: rt gi pixel {:.3f} ms, rt gi denoise {:.3f} ms a frame", kPrefix, frame, pass_timing_->LabelMsPerFrame("rt gi pixel"), pass_timing_->LabelMsPerFrame("rt gi denoise"));
  }
}

std::string GiPixel::CensusText() const {
  if (!ready_) {
    return {};
  }
  std::string why;
  for (uint32_t i = 1; i < uint32_t(rules::Why::kCount); ++i) {
    if (why_counts_[i] != 0) {
      why += std::format("{}{} {}", why.empty() ? "" : ", ", rules::WhyName(rules::Why(i)), why_counts_[i]);
    }
  }
  return std::format("; per-pixel pass: {} frames ({} raw), NRD attempts {} failures {}, {:.1f} MiB held; frames without it: {}", frames_run_, frames_raw_, nrd_attempts_.attempts, nrd_attempts_.failures, double(HeldBytes()) / (1024.0 * 1024.0),
                     why.empty() ? std::string("none") : why);
}

}  // namespace mcla::gpu

#include "denoiser_reference.h"

#include "denoiser_reference_rules.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <numbers>
#include <span>
#include <utility>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "car_rt_scene.h"
#include "city_hit_scene.h"
#include "denoiser_replay.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "descriptors.h"
#include "device.h"
#include "frame.h"
#include "host_passes.h"
#include "host_shaders.h"
#include "mc_engine/cinematic/capture_core.h"
#include "ray_regen_guides_rules.h"
#include "rt_world_frame.h"
#include "settings_ui/sha256.h"

namespace mcla::gpu::denoiser_reference {
namespace {

using mc::cinematic::director::Json;
using larecomp::settings_ui::Sha256;
using Clock = std::chrono::steady_clock;
using Layout = plume::RenderTextureLayout;
namespace Access = plume::RenderBufferAccess;
namespace Barrier = plume::RenderBarrierStage;
namespace capture = mc::cinematic::capture;
namespace rules = gi_pixel;
namespace guides = rayregen::guides;

constexpr size_t kSourcePixelBytes = 48;
constexpr size_t kMeanPixelBytes = 16;
constexpr size_t kStatusBytes = 7 * sizeof(uint32_t);
// Match the live reduction in denoiser_reference_buffers.hlsli.
constexpr uint32_t kLiveBuckets = 16, kLiveScale = 16384, kMaxLiveFrames = 600;
constexpr size_t kLiveFrameBytes = 3 * kLiveBuckets * sizeof(uint32_t);
static_assert(uint64_t(kMaxPixels / kLiveBuckets) * 32 * kLiveScale <= UINT32_MAX);
constexpr uint32_t kMaxRaysPerDispatch = 524288;
constexpr auto kStorage = plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS;

struct Session {
  Crop crop{};
  uint32_t offset = 0;
  uint64_t serial = 0, source_frame = 0, source_update = 0;
  uint32_t complete = 0, wanted = 0, live_wanted = 0;
  bool wait_for_city = false;
  bool hold_probes = true;
  bool capture_apply = false;
  CityReadiness city;
  Seeds seeds{};
  std::shared_ptr<Result> source, stage, live, applied;
  std::string error;
  Json error_details;
  Clock::time_point deadline, started;
};

std::atomic<bool> g_active = false;
std::mutex g_mutex;
Session g_session;

void Fail(std::string reason) {
  g_session.error = std::move(reason);
  REXLOG_WARN("[bounce reference] refused: {}", g_session.error);
}

template <class Range>
Json Array(const Range& range) {
  auto array = Json::Array();
  for (const auto& value : range) array.Push(value);
  return array;
}

std::string Digest(std::span<const uint32_t> words) {
  return words.empty() ? Sha256("") :
      Sha256(std::string_view(reinterpret_cast<const char*>(words.data()), words.size_bytes()));
}

struct Snapshot : PoseSnapshot {
  WorldRows world_rows{};
  std::array<uint64_t, 4> city{};
  std::array<float, 3> ground_baseline_down{};

  Json Facts() const {
    Json result = Json::Object();
    result.Set("render", Array(std::array{layout[0], layout[1]}));
    result.Set("effect_grid", Array(std::array{layout[4], layout[5]}));
    result.Set("trace_divisor", layout[0] / layout[4]);
    result.Set("jitter", Array(jitter));
    result.Set("position", Array(camera.position));
    result.Set("right", Array(camera.right));
    result.Set("up", Array(camera.up));
    result.Set("forward", Array(camera.forward));
    result.Set("sun_direction", Array(camera.sun_dir));
    result.Set("ambient_luma", camera.ambient);
    result.Set("sun_luma", camera.sun);
    result.Set("exposure_bias", exposure);
    Json diffuse_apply = Json::Object();
    diffuse_apply.Set("ground_baseline_down_rgb", Array(ground_baseline_down));
    diffuse_apply.Set("dead_band", camera.dead_band);
    diffuse_apply.Set("daylight_recovery", camera.daylight_recovery);
    result.Set("diffuse_apply", std::move(diffuse_apply));
    result.Set("light_sha256", Digest(lighting));
    result.Set("sky_and_reflection_gain", Array(std::bit_cast<std::array<float, 4>>(std::array{
        world_rows[16], world_rows[17], world_rows[18], world_rows[19]})));
    result.Set("lamp_sha256", Digest(lamps));
    result.Set("tlas_instances", tlas.size());
    std::vector<uint32_t> keys;
    keys.reserve(18 * tlas.size());
    for (const auto& instance : tlas) {
      keys.insert(keys.end(), {uint32_t(instance.generation), uint32_t(instance.generation >> 32),
                               instance.id, instance.mask, instance.hit_group, instance.cull_disabled ? 1u : 0u});
      keys.insert(keys.end(), instance.transform.begin(), instance.transform.end());
    }
    result.Set("tlas_sha256", Digest(keys));
    result.Set("hit_epoch", hit_epoch);
    result.Set("sectors_version", sectors_version);
    result.Set("textures_version", textures_version);
    result.Set("city_loading", city[0]);
    result.Set("city_high_sectors", city[1]);
    result.Set("city_lod_sectors", city[2]);
    result.Set("city_triangles", city[3]);
    result.Set("hour", std::bit_cast<float>(world_rows[rt_world::kRowStatus * 4 + 2]));
    result.Set("weather", world_rows[rt_world::kRowLight * 4 + 2]);
    result.Set("reach_metres", rules::kReachM);
    return result;
  }
};

Snapshot Inspect(const GiPixel::Inputs& in, uint32_t width, uint32_t height,
                 const CarRtScene& cars, const RtWorldFrame& world, const CityHitScene& hit) {
  Snapshot snap;
  snap.layout = {in.render[0], in.render[1], in.traced[0], in.traced[1], width, height,
                 in.multisampled ? 1u : 0u, in.sample0, std::bit_cast<uint32_t>(in.field->bounce_weight)};
  snap.camera = *in.camera;
  snap.exposure = in.capture_exposure_bias;
  const gi::Vec3 ground = gi::GroundBaseline(*in.field, {0.f, -1.f, 0.f});
  snap.ground_baseline_down = {ground.x, ground.y, ground.z};
  if (!in.capture_jitter || (*in.capture_jitter)[0] != 0.f || (*in.capture_jitter)[1] != 0.f) {
    snap.error = "reference sampling requires recorded zero render jitter";
    return snap;
  }
  if (in.render[1] != 1080 || width != in.render[0] || height != in.render[1]) {
    snap.error = std::format("reference sampling requires the full 1080-line grid (render {}x{}, bounce {}x{})",
                             in.render[0], in.render[1], width, height);
    return snap;
  }
  snap.jitter = *in.capture_jitter;
  const auto light = world.current();
  const auto instances = cars.ReferenceInstances(in.frame_slot);
  if (!light.rows || instances.empty() || instances.size() != cars.View().instance_count || !hit.book()) {
    snap.error = "the bounce trace did not expose its lighting or complete top level";
    return snap;
  }
  std::copy_n(light.rows, snap.world_rows.size(), snap.world_rows.begin());
  snap.lighting = TraceLighting(snap.world_rows);
  if (light.lamp_words) snap.lamps.assign(light.lamp_words, light.lamp_words + light.lamp_rows * 4);
  snap.tlas.assign(instances.begin(), instances.end());
  snap.hit_epoch = hit.epoch();
  snap.sectors_version = hit.book()->table().version();
  snap.textures_version = hit.textures().version();
  snap.city = cars.ReferenceCityState();
  return snap;
}

Json CameraFacts(const Snapshot& snapshot) {
  guides::CameraInputs input;
  const auto& view = snapshot.camera;
  std::copy_n(view.right, 3, input.right);
  std::copy_n(view.up, 3, input.up);
  std::copy_n(view.forward, 3, input.forward);
  std::copy_n(view.position, 3, input.position);
  std::copy_n(view.lin, 4, input.lin);
  input.tan_half_fov[0] = view.tan_x;
  input.tan_half_fov[1] = view.tan_y;
  auto camera = guides::BuildCamera(input, true);
  for (size_t i = 0; i < 16; i += 4) camera.projection[i + 2] = camera.projection[i + 3] - camera.projection[i + 2];
  auto json = Json::Object();
  json.Set("world_to_view", Array(camera.view));
  json.Set("view_to_clip", Array(camera.projection));
  json.Set("jitter", Array(snapshot.jitter));
  return json;
}

struct Push {
  rules::Push live;
  Crop crop;
  std::array<uint32_t, 4> sampling{};
  std::array<uint32_t, 4> probes{};
};
static_assert(sizeof(Push) == 80);

using ProbeImages = std::array<const HostImage*, 3>;

ProbeImages ProbeProducts(const GiField& field) {
  return {&field.irradiance(), &field.moments(), &field.weight()};
}

// Use the capture copy alignment on both backends. Only the three
// products' tight rows are hashed, never the copy padding.
struct ProbeReadback {
  struct Plane {
    size_t offset = 0;
    uint32_t width = 0, height = 0, texel = 0, pitch = 0;
  };
  std::array<Plane, 3> planes{};
  std::unique_ptr<plume::RenderBuffer> buffer;
  size_t bytes = 0;

  bool Record(Device& device, plume::RenderCommandList& list, const ProbeImages& images) {
    constexpr std::array formats{plume::RenderFormat::R16G16B16A16_FLOAT,
                                 plume::RenderFormat::R16G16_FLOAT, plume::RenderFormat::R8_UNORM};
    constexpr std::array texels{gi::TexelBytes(gi::kIrradianceFormat), gi::TexelBytes(gi::kMomentsFormat),
                                gi::TexelBytes(gi::kWeightFormat)};
    bytes = 0;
    for (size_t i = 0; i < images.size(); ++i) {
      const auto& image = *images[i];
      if (!image.texture || !image.width || !image.height || image.samples != 1 || image.format != formats[i]) return false;
      const uint32_t pitch = (image.width * texels[i] + 255) / 256 * 256;
      const size_t offset = (bytes + 511) / 512 * 512;
      planes[i] = {offset, image.width, image.height, texels[i], pitch};
      bytes = offset + size_t(pitch) * image.height;
    }
    buffer = device.CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(bytes), "bounce reference probe hash");
    if (!buffer) return false;
    for (size_t i = 0; i < images.size(); ++i) {
      const auto& image = *images[i];
      const auto& plane = planes[i];
      list.barriers(Barrier::COPY, plume::RenderTextureBarrier(image.texture.get(), Layout::COPY_SOURCE));
      list.copyTextureRegion(
          plume::RenderTextureCopyLocation::PlacedFootprint(buffer.get(), image.format, plane.width, plane.height,
                                                            1, plane.pitch / plane.texel, plane.offset),
          plume::RenderTextureCopyLocation::Subresource(image.texture.get()));
      list.barriers(Barrier::GRAPHICS_AND_COMPUTE, plume::RenderTextureBarrier(image.texture.get(), image.layout));
    }
    return true;
  }

  std::string Hash() const {
    if (!buffer) return {};
    const plume::RenderRange range{0, bytes}, no_write{0, 0};
    const auto* data = static_cast<const char*>(buffer->map(0, &range));
    if (!data) return {};
    std::string packed;
    packed.reserve(bytes + 128);
    for (const auto& plane : planes) {
      packed += std::format("{}x{}/{}\n", plane.width, plane.height, plane.texel);
      for (uint32_t y = 0; y < plane.height; ++y) {
        packed.append(data + plane.offset + size_t(y) * plane.pitch, plane.width * plane.texel);
      }
    }
    buffer->unmap(0, &no_write);
    return Sha256(packed);
  }
};

}  // namespace

bool Active() { return g_active.load(std::memory_order_acquire); }

std::string Watch(const Crop& crop, uint32_t capture_offset, bool capture_apply) {
  const std::lock_guard lock(g_mutex);
  if (Active()) return "a bounce reference session already exists";
  if (ReplayFeeding()) return "bounce reference sampling is unavailable while replay feeds bounce";
  if (!crop[2] || !crop[3] || uint64_t(crop[2]) * crop[3] > kMaxPixels || capture_offset == 0 || capture_offset > 600) {
    return "the crop or source frame offset exceeds the reference budget";
  }
  g_session = Session{.crop = crop, .offset = capture_offset, .serial = g_session.serial + 1,
                      .capture_apply = capture_apply,
                      .deadline = Clock::now() + std::chrono::minutes(5)};
  g_active.store(true, std::memory_order_release);
  return {};
}

bool ReplayFeeding() {
  const auto replay = mc::cinematic::DenoiserReplaySpec();
  return replay && !replay->source.empty();
}

void WaitForCity() {
  const std::lock_guard lock(g_mutex);
  g_session.wait_for_city = true;
  g_session.city = {};
}

void EndCityWait() {
  const std::lock_guard lock(g_mutex);
  g_session.wait_for_city = false;
}

Json CityStatus() {
  const std::lock_guard lock(g_mutex);
  auto result = Json::Object();
  result.Set("stable_frames", g_session.city.stable);
  result.Set("loading", g_session.city.loading);
  result.Set("texture_pending_bytes", g_session.city.texture_pending_bytes);
  result.Set("instances", g_session.city.instances);
  result.Set("sectors_version", g_session.city.sectors);
  result.Set("textures_version", g_session.city.textures);
  return result;
}

void RefuseReplay() {
  const std::lock_guard lock(g_mutex);
  if (Active() && g_session.error.empty()) Fail("bounce reference sampling is unavailable while replay feeds bounce");
}

std::string Stage(const Seeds& seeds, uint32_t rays, uint64_t source_frame, uint64_t source_update) {
  const std::lock_guard lock(g_mutex);
  if (!Active() || !g_session.source) return "there is no verified running bounce crop";
  if (!g_session.error.empty()) return g_session.error;
  if (ReplayFeeding()) return "bounce reference sampling is unavailable while replay feeds bounce";
  if (g_session.live_wanted || g_session.complete != g_session.wanted) return "another bounce reference dispatch request is running";
  if (source_frame != g_session.source_frame || source_update != g_session.source_update) {
    return "the requested source frame or update differs from the running crop";
  }
  if (const auto error = StageProblem(seeds, rays, g_session.complete, g_session.seeds); !error.empty()) {
    return std::string(error);
  }
  g_session.stage.reset();
  g_session.seeds = seeds;
  g_session.wanted = rays;
  g_session.started = Clock::now();
  g_session.deadline = g_session.started + std::chrono::minutes(5);
  return {};
}

std::string Live(uint32_t frames, bool hold_probes) {
  const std::lock_guard lock(g_mutex);
  if (!Active() || !g_session.source) return "there is no verified running bounce crop";
  if (!g_session.error.empty()) return g_session.error;
  if (ReplayFeeding()) return "bounce reference sampling is unavailable while replay feeds bounce";
  if (g_session.live_wanted || g_session.complete != g_session.wanted || frames < 256 || frames > kMaxLiveFrames) {
    return "live comparison needs 256 through 600 frames and an idle session";
  }
  g_session.live.reset();
  g_session.live_wanted = frames;
  g_session.hold_probes = hold_probes;
  g_session.started = Clock::now();
  g_session.deadline = g_session.started + std::chrono::minutes(5);
  return {};
}

std::string Restart() {
  const std::lock_guard lock(g_mutex);
  if (!Active() || !g_session.source || !g_session.error.empty() || g_session.live_wanted || g_session.complete != g_session.wanted) {
    return "a completed source and idle reference session are required to restart sampling";
  }
  g_session.complete = g_session.wanted = 0;
  g_session.stage.reset();
  return {};
}

void Cancel() {
  const std::lock_guard lock(g_mutex);
  g_active.store(false, std::memory_order_release);
  g_session.source.reset();
  g_session.stage.reset();
  g_session.live.reset();
  g_session.applied.reset();
}

std::shared_ptr<const Result> Poll(Payload payload, std::string& error, Json& details) {
  const std::lock_guard lock(g_mutex);
  if (!Active()) {
    error = "no bounce reference session is active";
    return {};
  }
  if (payload == Payload::kApplied && !g_session.capture_apply) {
    error = "this bounce reference did not request an apply crop";
    return {};
  }
  const auto& result = payload == Payload::kSource ? g_session.source :
                       payload == Payload::kLive ? g_session.live :
                       payload == Payload::kApplied ? g_session.applied : g_session.stage;
  if (g_session.error.empty() && Clock::now() >= g_session.deadline && !result) Fail("the bounce reference deadline expired");
  error = g_session.error;
  details = g_session.error_details;
  return error.empty() ? result : nullptr;
}

class Pass::Impl {
 public:
  Impl(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, const CarRtScene& cars)
      : device_(device), frames_(frames), heap_(heap), passes_(passes), cars_(cars) {}
  ~Impl() { Release(); }

  void BindLiveProbes(plume::RenderBuffer& rows, uint64_t frame);
  void Record(plume::RenderCommandList& list, const GiPixel::Inputs& in, const rules::Push& live,
              uint32_t width, uint32_t height, const HostImage& signal, const GiField& field,
              const RtWorldFrame& world, const CityHitScene& hit, plume::RenderBuffer& rows);
  void BeginApply(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                  Layout layout, uint32_t width, uint32_t height, uint32_t scale, uint32_t samples, uint64_t frame, bool composite);
  void EndApply(plume::RenderCommandList& list, const denoiser::Plan& plan, denoiser::Outcome outcome);
  void Present(uint64_t tag);

 private:
  bool Prepare(bool ms);
  bool Allocate();
  bool Freeze(plume::RenderCommandList& list, const GiPixel::Inputs& in, const GiField& field);
  void Release();
  void ReleaseBuffers();
  void Readback(plume::RenderCommandList& list, size_t bytes);
  void CopyApply(plume::RenderCommandList& list, size_t offset);
  bool PublishApply();
  void Drain();

  Device& device_;
  FrameRing& frames_;
  BindlessHeap& heap_;
  HostPasses& passes_;
  const CarRtScene& cars_;
  plume::RenderDescriptorSetBuilder builder_;
  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::array<std::unique_ptr<plume::RenderPipeline>, 2> pipeline_;
  std::array<uint32_t, 8> binding_{};
  std::array<HostImage, 3> frozen_;
  std::array<uint32_t, gi::kGpuFrameBytes / sizeof(uint32_t)> frozen_probe_rows_{};
  ProbeReadback source_probes_, start_probes_, end_probes_, frozen_start_probes_, frozen_end_probes_;
  std::string source_probe_hash_;
  uint64_t frozen_binding_frame_ = 0;
  std::unique_ptr<plume::RenderBuffer> output_, source_pixels_, sums_, frozen_rows_, readback_, zero_, world_, lamps_;
  std::unique_ptr<plume::RenderBuffer> apply_readback_;
  plume::RenderTexture* apply_target_ = nullptr;
  Layout apply_layout_ = Layout::UNKNOWN;
  size_t apply_plane_bytes_ = 0;
  uint32_t apply_pitch_ = 0;
  std::optional<denoiser::Result> apply_route_;
  bool apply_composite_ = false;
  uint64_t serial_ = 0;
  SourceSelection selection_;
  uint64_t candidate_frame_ = 0;
  uint32_t pixels_ = 0, valid_ = 0;
  uint32_t batch_ = 0, samples_ = 0;
  uint32_t dispatches_ = 0, presents_ = 0;
  uint64_t first_dispatch_frame_ = 0, last_dispatch_frame_ = 0;
  size_t source_bytes_ = 0, stage_bytes_ = 0, pending_bytes_ = 0;
  bool have_held_ = false, recorded_ = false;
  std::string candidate_error_;
  FrameWork work_;
  Snapshot source_, held_;
  Json deltas_;
};

bool Pass::Impl::Prepare(bool ms) {
  if (!layout_) {
    builder_.begin();
    binding_[0] = builder_.addByteAddressBuffer(rules::kBindRows);
    binding_[1] = builder_.addReadWriteTexture(rules::kBindSignal);
    binding_[2] = builder_.addByteAddressBuffer(5);
    binding_[3] = builder_.addByteAddressBuffer(6);
    binding_[4] = builder_.addReadWriteByteAddressBuffer(7);
    binding_[5] = builder_.addReadWriteByteAddressBuffer(8);
    binding_[6] = builder_.addStructuredBuffer(10);
    binding_[7] = builder_.addStructuredBuffer(11);
    builder_.end();
    plume::RenderPipelineLayoutBuilder layout;
    layout.begin(false, false);
    layout.addDescriptorSet(heap_.texture_set_builder());
    layout.addDescriptorSet(heap_.texture_set_builder());
    layout.addDescriptorSet(heap_.sampler_set_builder());
    layout.addDescriptorSet(builder_);
    layout.addDescriptorSet(cars_.SetDesc());
    layout.addPushConstant(0, rules::kPushSpace, sizeof(Push), plume::RenderShaderStageFlag::COMPUTE);
    layout.end();
    layout_ = device_.CreatePipelineLayout(layout, "bounce reference layout");
    if (!layout_) return false;
  }
  if (!pipeline_[ms]) {
    const auto blob = DenoiserReferenceShader(ms);
    auto shader = passes_.CreateShader(blob.data, blob.size, blob.name);
    if (!shader) return false;
    pipeline_[ms] = device_.CreateComputePipeline(
        plume::RenderComputePipelineDesc(layout_.get(), shader.get(), rules::kGroup, rules::kGroup, 1), blob.name);
  }
  return bool(pipeline_[ms]);
}

bool Pass::Impl::Allocate() {
  if (output_) return true;
  pixels_ = g_session.crop[2] * g_session.crop[3];
  source_bytes_ = pixels_ * kSourcePixelBytes;
  stage_bytes_ = pixels_ * kBatches * kMeanPixelBytes + kStatusBytes;
  const size_t live_bytes = kMaxLiveFrames * kLiveFrameBytes;
  output_ = device_.CreateBuffer(plume::RenderBufferDesc::DefaultBuffer(stage_bytes_ + live_bytes, kStorage), "bounce reference output");
  sums_ = device_.CreateBuffer(plume::RenderBufferDesc::DefaultBuffer(stage_bytes_ - kStatusBytes, kStorage), "bounce reference sums");
  source_pixels_ = device_.CreateBuffer(plume::RenderBufferDesc::DefaultBuffer(source_bytes_, plume::RenderBufferFlag::STORAGE), "bounce source receiver");
  readback_ = device_.CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(stage_bytes_ + live_bytes), "bounce reference readback");
  frozen_rows_ = device_.CreateBuffer(plume::RenderBufferDesc::UploadBuffer(gi_apply::kBufferBytes, plume::RenderBufferFlag::STORAGE), "bounce reference camera and probe rows");
  zero_ = device_.CreateBuffer(plume::RenderBufferDesc::UploadBuffer(kStatusBytes + live_bytes), "bounce reference counters zero");
  world_ = device_.CreateBuffer(plume::RenderBufferDesc::UploadBuffer(rt_world::kWorldBytes, plume::RenderBufferFlag::STORAGE), "bounce reference lights");
  if (!output_ || !sums_ || !source_pixels_ || !readback_ || !frozen_rows_ || !zero_ || !world_) return false;
  void* data = zero_->map();
  if (!data) return false;
  std::memset(data, 0, kStatusBytes + live_bytes);
  zero_->unmap();
  return true;
}

bool Pass::Impl::Freeze(plume::RenderCommandList& list, const GiPixel::Inputs& in, const GiField& field) {
  void* data = frozen_rows_->map();
  if (!data) return false;
  std::memcpy(data, in.rows->data(), gi_apply::kBufferBytes);
  std::memcpy(frozen_probe_rows_.data(), in.rows->data(), gi::kGpuFrameBytes);
  frozen_rows_->unmap();
  data = world_->map();
  if (!data) return false;
  std::memcpy(data, source_.world_rows.data(), rt_world::kWorldBytes);
  world_->unmap();
  const uint64_t lamp_bytes = std::max<size_t>(16, source_.lamps.size() * sizeof(uint32_t));
  frames_.Retire(std::move(lamps_));
  lamps_ = device_.CreateBuffer(plume::RenderBufferDesc::UploadBuffer(lamp_bytes, plume::RenderBufferFlag::STORAGE), "bounce reference emitters");
  if (!lamps_ || !(data = lamps_->map())) return false;
  if (source_.lamps.empty()) std::memset(data, 0, lamp_bytes);
  else std::memcpy(data, source_.lamps.data(), lamp_bytes);
  lamps_->unmap();
  const auto products = ProbeProducts(field);
  for (size_t i = 0; i < frozen_.size(); ++i) {
    const auto& source = *products[i];
    auto& copy = frozen_[i];
    if (!source.texture || !passes_.EnsureImage(copy, source.width, source.height, source.format, "bounce reference probe snapshot",
                                                plume::RenderTextureFlag::STORAGE)) return false;
    const plume::RenderTextureBarrier copy_barriers[] = {{source.texture.get(), Layout::COPY_SOURCE},
                                                        {copy.texture.get(), Layout::COPY_DEST}};
    list.barriers(Barrier::COPY, nullptr, 0, copy_barriers, 2);
    list.copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(copy.texture.get()),
                           plume::RenderTextureCopyLocation::Subresource(source.texture.get()));
    const plume::RenderTextureBarrier read_barriers[] = {{source.texture.get(), source.layout}, {copy.texture.get(), Layout::SHADER_READ}};
    list.barriers(Barrier::GRAPHICS_AND_COMPUTE, nullptr, 0, read_barriers, 2);
    copy.layout = Layout::SHADER_READ;
    frozen_probe_rows_[4 * gi::kRowSlots + i] = copy.slot;
  }
  return source_probes_.Record(device_, list, {&frozen_[0], &frozen_[1], &frozen_[2]});
}

void Pass::Impl::BindLiveProbes(plume::RenderBuffer& rows, uint64_t frame) {
  const std::lock_guard lock(g_mutex);
  if (!Active() || serial_ != g_session.serial || !g_session.hold_probes || !g_session.live_wanted ||
      !g_session.error.empty() || dispatches_ >= g_session.live_wanted || work_) return;
  auto* data = rows.map();
  if (!data) return Fail("could not bind the frozen probes to the production trace");
  std::memcpy(data, frozen_probe_rows_.data(), gi::kGpuFrameBytes);
  rows.unmap();
  frozen_binding_frame_ = frame;
}

void Pass::Impl::ReleaseBuffers() {
  for (auto& image : frozen_) {
    if (image.texture) passes_.ReleaseImage(image);
  }
  frames_.Retire(std::move(output_));
  frames_.Retire(std::move(sums_));
  frames_.Retire(std::move(source_pixels_));
  frames_.Retire(std::move(readback_));
  frames_.Retire(std::move(apply_readback_));
  apply_target_ = nullptr;
  apply_route_.reset();
  frames_.Retire(std::move(frozen_rows_));
  frames_.Retire(std::move(zero_));
  frames_.Retire(std::move(world_));
  frames_.Retire(std::move(lamps_));
  frames_.Retire(std::move(source_probes_.buffer));
  frames_.Retire(std::move(start_probes_.buffer));
  frames_.Retire(std::move(end_probes_.buffer));
  frames_.Retire(std::move(frozen_start_probes_.buffer));
  frames_.Retire(std::move(frozen_end_probes_.buffer));
  source_probe_hash_.clear();
  frozen_binding_frame_ = 0;
  work_.reset();
}

void Pass::Impl::Release() {
  ReleaseBuffers();
  selection_ = {};
  have_held_ = recorded_ = false;
  candidate_error_.clear();
  batch_ = samples_ = dispatches_ = presents_ = 0;
}

void Pass::Impl::Readback(plume::RenderCommandList& list, size_t bytes) {
  list.barriers(Barrier::COPY, plume::RenderBufferBarrier(output_.get(), Access::READ));
  list.copyBufferRegion(plume::RenderBufferReference(readback_.get(), 0), plume::RenderBufferReference(output_.get(), 0), bytes);
  pending_bytes_ = bytes;
  work_ = frames_.TrackWork();
  if (!work_) Fail("could not track the bounce reference's frame fence");
}

void Pass::Impl::BeginApply(plume::RenderCommandList& list, plume::RenderTexture& texture,
                            plume::RenderFormat format, Layout layout, uint32_t width, uint32_t height,
                            uint32_t scale, uint32_t samples, uint64_t frame, bool composite) {
  const std::lock_guard lock(g_mutex);
  if (!Active() || serial_ != g_session.serial || !g_session.capture_apply || g_session.source ||
      !recorded_ || !work_ || frame != candidate_frame_) return;
  if (samples != 1 || format != plume::RenderFormat::R16G16B16A16_FLOAT) {
    candidate_error_ = "the apply crop needs a single-sample FP16 scene colour target";
    return;
  }
  if (!ApplyTargetMatches(source_.layout[4], source_.layout[5], width, height, scale)) {
    candidate_error_ = "the apply target does not match the bounce reference grid";
    return;
  }
  apply_pitch_ = (g_session.crop[2] * 8 + 255) / 256 * 256;
  apply_plane_bytes_ = (size_t(apply_pitch_) * g_session.crop[3] + 511) / 512 * 512;
  apply_readback_ = device_.CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(2 * apply_plane_bytes_),
                                         "bounce apply colour readback");
  if (!apply_readback_) {
    candidate_error_ = "could not allocate the bounce apply readback";
    return;
  }
  apply_target_ = &texture;
  apply_composite_ = composite;
  apply_layout_ = layout;
  CopyApply(list, 0);
}

void Pass::Impl::CopyApply(plume::RenderCommandList& list, size_t offset) {
  const auto [x, y, width, height] = g_session.crop;
  const plume::RenderBox box(x, y, x + width, y + height);
  list.barriers(Barrier::COPY, plume::RenderTextureBarrier(apply_target_, Layout::COPY_SOURCE));
  list.copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(apply_readback_.get(),
                            plume::RenderFormat::R16G16B16A16_FLOAT, width, height, 1, apply_pitch_ / 8, offset),
                         plume::RenderTextureCopyLocation::Subresource(apply_target_), 0, 0, 0, &box);
  list.barriers(Barrier::GRAPHICS, plume::RenderTextureBarrier(apply_target_, apply_layout_));
}

void Pass::Impl::EndApply(plume::RenderCommandList& list, const denoiser::Plan& plan, denoiser::Outcome outcome) {
  const std::lock_guard lock(g_mutex);
  if (!Active() || serial_ != g_session.serial || !apply_target_) return;
  CopyApply(list, apply_plane_bytes_);
  apply_target_ = nullptr;
  // PublishApply runs only once the shared source fence has completed.
  outcome.submission = denoiser::Submission::kSubmitted;
  apply_route_ = denoiser::Complete(plan, outcome);
}

bool Pass::Impl::PublishApply() {
  if (!apply_readback_ || !apply_route_) return false;
  const plume::RenderRange range{0, 2 * apply_plane_bytes_}, no_write{0, 0};
  const auto* data = static_cast<const uint8_t*>(apply_readback_->map(0, &range));
  if (!data) return false;
  auto applied = std::make_shared<Result>();
  const uint32_t row_bytes = 8 * g_session.crop[2];
  const uint32_t height = g_session.crop[3];
  applied->bytes.resize(size_t(row_bytes) * height * 2);
  for (uint32_t plane = 0; plane < 2; ++plane) {
    for (uint32_t y = 0; y < height; ++y) {
      std::memcpy(applied->bytes.data() + (size_t(plane) * height + y) * row_bytes,
                  data + plane * apply_plane_bytes_ + size_t(y) * apply_pitch_, row_bytes);
    }
  }
  apply_readback_->unmap(0, &no_write);
  apply_readback_.reset();
  applied->facts = Json::Object();
  applied->facts.Set("frame", candidate_frame_);
  applied->facts.Set("update", g_session.source_update);
  applied->facts.Set("crop", Array(g_session.crop));
  applied->facts.Set("format", "rgba16_float");
  applied->facts.Set("apply_mode", apply_composite_ ? "composite" : "standalone");
  applied->facts.Set("denoiser_used", denoiser::Name(*apply_route_->used));
  applied->facts.Set("denoiser_reason", denoiser::Name(apply_route_->reason));
  g_session.applied = std::move(applied);
  return true;
}

void Pass::Impl::Drain() {
  if (!work_ || !FrameWorkSettled(work_)) return;
  const bool source = !g_session.source;
  if ((source && !selection_.selected) || !g_session.error.empty()) {
    work_.reset();
    return;
  }
  if (!FrameWorkCompleted(work_)) {
    Fail("the bounce reference's GPU work was discarded");
    return;
  }
  const plume::RenderRange range{0, pending_bytes_}, no_write{0, 0};
  const auto* data = static_cast<const uint8_t*>(readback_->map(0, &range));
  if (!data) {
    Fail("could not map the completed bounce reference readback");
    return;
  }
  auto result = std::make_shared<Result>();
  result->bytes.assign(data, data + pending_bytes_);
  readback_->unmap(0, &no_write);
  work_.reset();
  if (source) {
    if (g_session.capture_apply && !PublishApply()) return Fail("could not read colour around the same bounce apply draw");
    source_probe_hash_ = source_probes_.Hash();
    source_probes_.buffer.reset();  // The source readback fence covers these copies too.
    if (source_probe_hash_.empty()) return Fail("could not hash the source probe textures");
    valid_ = 0;
    for (uint32_t i = 0; i < pixels_; ++i) valid_ += result->bytes[i * kSourcePixelBytes + 44];
    if (valid_ < 256 || 10 * valid_ < 9 * pixels_) {
      Fail(std::format("the running crop has only {} supported receivers out of {}", valid_, pixels_));
      return;
    }
    g_session.source_frame = candidate_frame_;
    result->facts = source_.Facts();
    result->facts.Set("crop", Array(g_session.crop));
    result->facts.Set("frame", candidate_frame_);
    result->facts.Set("update", g_session.source_update);
    result->facts.Set("valid_pixels", valid_);
    result->facts.Set("probe_sha256", source_probe_hash_);
    result->facts.Set("camera", CameraFacts(source_));
    result->facts.Set("api", BackendName());
    result->facts.Set("adapter", device_.description().name);
    result->facts.Set("driver", std::to_string(device_.description().driverVersion));
    g_session.source = std::move(result);
    REXLOG_INFO("[bounce reference] source {}", g_session.source->facts.Dump());
    return;
  }
  std::array<uint32_t, kStatusBytes / sizeof(uint32_t)> status{};
  std::memcpy(status.data(), result->bytes.data() + stage_bytes_ - kStatusBytes, kStatusBytes);
  if (status[0]) {
    Fail(std::format("the bounce receiver changed in {} pixel dispatches", status[0]));
    return;
  }
  const bool live = g_session.live_wanted != 0;
  const double elapsed = std::chrono::duration<double>(Clock::now() - g_session.started).count();
  result->facts = held_.Facts();
  result->facts.Set("crop", Array(g_session.crop));
  result->facts.Set("deltas", deltas_);
  result->facts.Set("source_frame", g_session.source_frame);
  result->facts.Set("source_update", g_session.source_update);
  result->facts.Set("valid_pixels", valid_);
  result->facts.Set("seconds", elapsed);
  result->facts.Set("dispatches", dispatches_);
  result->facts.Set("presented_frames", presents_);
  result->facts.Set("first_dispatch_frame", first_dispatch_frame_);
  result->facts.Set("last_dispatch_frame", last_dispatch_frame_);
  result->facts.Set("observed_lamp_sha256", Digest(held_.lamps));
  result->facts.Set("lamp_sha256", Digest(source_.lamps));  // the reference dispatch binds these actual source rows
  auto& published = live ? g_session.live : g_session.stage;
  if (live) {
    if (status[6]) return Fail("the live crop had non-finite RGB or radiance outside [0, 32]");
    // Reduce bucket sums to one spatial RGB mean per dispatch. Append these
    // float triples after the averaged crop in the delivered payload.
    const size_t crop_bytes = pixels_ * kMeanPixelBytes;
    for (uint32_t frame = 0; frame < g_session.live_wanted; ++frame) {
      std::array<uint32_t, 3 * kLiveBuckets> buckets;
      std::memcpy(buckets.data(), result->bytes.data() + stage_bytes_ + frame * kLiveFrameBytes, kLiveFrameBytes);
      std::array<float, 3> means{};
      for (size_t channel = 0; channel < means.size(); ++channel) {
        uint64_t sum = 0;
        for (size_t bucket = 0; bucket < kLiveBuckets; ++bucket) sum += buckets[3 * bucket + channel];
        means[channel] = float(double(sum) / (uint64_t(valid_) * kLiveScale));
      }
      std::memcpy(result->bytes.data() + crop_bytes + frame * sizeof(means), means.data(), sizeof(means));
    }
    result->bytes.resize(crop_bytes + g_session.live_wanted * 3 * sizeof(float));
    auto start_hash = start_probes_.Hash();
    auto end_hash = end_probes_.Hash();
    const auto frozen_start_hash = g_session.hold_probes ? frozen_start_probes_.Hash() : start_hash;
    const auto frozen_end_hash = g_session.hold_probes ? frozen_end_probes_.Hash() : end_hash;
    start_probes_.buffer.reset();
    end_probes_.buffer.reset();
    frozen_start_probes_.buffer.reset();
    frozen_end_probes_.buffer.reset();
    if (start_hash.empty() || end_hash.empty() || frozen_start_hash.empty() || frozen_end_hash.empty()) {
      return Fail("could not hash the live probe endpoints");
    }
    result->facts.Set("hold_probes", g_session.hold_probes);
    result->facts.Set("probe_start_sha256", frozen_start_hash);
    result->facts.Set("probe_end_sha256", frozen_end_hash);
    result->facts.Set("evolving_probe_start_sha256", std::move(start_hash));
    result->facts.Set("evolving_probe_end_sha256", std::move(end_hash));
    result->facts.Set("live_frames", g_session.live_wanted);
    g_session.live_wanted = 0;
  } else {
    result->bytes.resize(stage_bytes_ - kStatusBytes);
    const uint64_t rays = uint64_t(valid_) * 2 * (g_session.wanted - g_session.complete);
    if (uint64_t(status[2]) + status[3] + status[4] + status[5] != rays) {
      return Fail(std::format("reference census counts {} city, {} car, {} missed and {} without data for {} primary rays",
                              status[2], status[3], status[4], status[5], rays));
    }
    result->facts.Set("rays_per_group", g_session.wanted);
    result->facts.Set("batch_streams", Array(g_session.seeds));
    result->facts.Set("primary_rays", rays);
    result->facts.Set("shadow_rays", status[1]);
    result->facts.Set("city_hits", status[2]);
    result->facts.Set("car_hits", status[3]);
    result->facts.Set("misses", status[4]);
    result->facts.Set("no_data", status[5]);
    g_session.complete = g_session.wanted;
  }
  published = std::move(result);
  batch_ = samples_ = dispatches_ = presents_ = 0;
  REXLOG_INFO("[bounce reference] {} {}", live ? "live" : "stage", published->facts.Dump());
}

void Pass::Impl::Record(plume::RenderCommandList& list, const GiPixel::Inputs& in, const rules::Push& live,
                        uint32_t width, uint32_t height, const HostImage& signal, const GiField& field,
                        const RtWorldFrame& world, const CityHitScene& hit, plume::RenderBuffer& rows) {
  const std::lock_guard lock(g_mutex);
  if (!Active()) return;
  if (serial_ != g_session.serial) {
    Release();
    serial_ = g_session.serial;
  }
  const bool source = !g_session.source;
  if (g_session.wait_for_city && g_session.city.frame != in.frame) {
    const auto instances = cars_.ReferenceInstances(in.frame_slot);
    const auto* book = hit.book();
    const auto city = cars_.ReferenceCityState();
    const auto textures = hit.texture_set().stats();
    const uint64_t pending = textures.committed_bytes - std::min(textures.committed_bytes, textures.held_bytes);
    g_session.city.Observe(in.frame, static_cast<uint32_t>(city[0]), instances.size(), book ? book->table().version() : 0,
                           hit.textures().version(), pending);
  }
  if (!g_session.error.empty()) return;
  const bool live_mean = g_session.live_wanted != 0;
  if (source ? !selection_.WantsCandidate(g_session.offset) : (!live_mean && g_session.complete == g_session.wanted)) return;
  if (Clock::now() >= g_session.deadline) return Fail("the bounce reference render deadline expired");
  if (recorded_ || (source && (work_ || !candidate_error_.empty()))) return;
  const auto refuse = [source, this](std::string reason) {
    if (source) candidate_error_ = std::move(reason);
    else Fail(std::move(reason));
  };
  const auto& crop = g_session.crop;
  if (uint64_t(crop[0]) + crop[2] > width || uint64_t(crop[1]) + crop[3] > height) {
    return refuse("the requested crop lies outside the actual bounce grid");
  }
  Snapshot snapshot = Inspect(in, width, height, cars_, world, hit);
  if (!snapshot.error.empty()) return refuse(std::move(snapshot.error));
  if (source) {
    source_ = std::move(snapshot);
    candidate_frame_ = in.frame;
  } else {
    auto comparison = Json::Object();
    const auto compared = (have_held_ ? held_ : source_).Compare(snapshot, have_held_);
    const auto& error = compared.error;
    comparison.Set("camera_metres", compared.camera_metres);
    comparison.Set("camera_degrees", compared.camera_degrees);
    comparison.Set("actor_part_metres", compared.actor_metres);
    comparison.Set("actor_part_degrees", compared.actor_degrees);
    if (!error.empty() || !have_held_) {
      REXLOG_INFO("[bounce reference] observed held candidate for source frame {} update {}: {}",
                  g_session.source_frame, g_session.source_update, snapshot.Facts().Dump());
    }
    if (!error.empty()) {
      g_session.error_details = Json::Object();
      g_session.error_details.Set("residency_changed", compared.residency_changed);
      g_session.error_details.Set("actor_transform_changed", compared.actor_transform_changed);
      g_session.error_details.Set("held", snapshot.Facts());
      return Fail(error);
    }
    if (!have_held_) {
      held_ = std::move(snapshot);
      deltas_ = std::move(comparison);
      have_held_ = true;
    }
    if (work_) return;  // Still verify the held render while the last batch is in flight.
  }
  if (!Prepare(in.multisampled) || !Allocate()) return refuse("could not allocate the bounce reference pipeline or buffers");
  if (source && !Freeze(list, in, field)) return refuse("could not snapshot the running bounce shading inputs");
  auto set = device_.CreateDescriptorSet(builder_, uint32_t(binding_.size()), 0, "bounce reference set");
  if (!set) return refuse("could not allocate the bounce reference descriptor set");
  set->setBuffer(binding_[0], &rows, rules::kBufferAlloc);
  set->setTexture(binding_[1], signal.texture.get(), Layout::GENERAL, signal.view.get());
  set->setBuffer(binding_[2], frozen_rows_.get(), gi_apply::kBufferBytes);
  set->setBuffer(binding_[3], source_pixels_.get(), source_bytes_);
  const size_t live_bytes = g_session.live_wanted * kLiveFrameBytes;
  set->setBuffer(binding_[4], output_.get(), stage_bytes_ + live_bytes);
  set->setBuffer(binding_[5], sums_.get(), stage_bytes_ - kStatusBytes);
  const plume::RenderBufferStructuredView light_rows(16, 0);
  set->setBuffer(binding_[6], world_.get(), rt_world::kWorldBytes, &light_rows);
  set->setBuffer(binding_[7], lamps_.get(), std::max<size_t>(16, source_.lamps.size() * sizeof(uint32_t)), &light_rows);

  Push push{live, crop};
  const uint32_t first = g_session.complete / 8;
  const uint32_t end = g_session.wanted / 8;
  uint32_t count = 0;
  if (!source) {
    if (!dispatches_) {
      list.barriers(Barrier::COPY, plume::RenderBufferBarrier(output_.get(), Access::WRITE));
      list.copyBufferRegion(plume::RenderBufferReference(output_.get(), stage_bytes_ - kStatusBytes),
                             plume::RenderBufferReference(zero_.get(), 0), kStatusBytes + live_bytes);
    }
    push.probes = {frozen_[0].slot, frozen_[1].slot, frozen_[2].slot, live_mean ? 2u : 1u};
    if (live_mean) {
      if (g_session.hold_probes && frozen_binding_frame_ != in.frame) {
        return Fail("the production trace did not bind the source probe textures");
      }
      if (dispatches_ && in.frame != last_dispatch_frame_ + 1) {
        return Fail("the live bounce comparison did not trace consecutive frames");
      }
      auto* endpoint = !dispatches_ ? &start_probes_ : dispatches_ + 1 == g_session.live_wanted ? &end_probes_ : nullptr;
      if (endpoint && !endpoint->Record(device_, list, ProbeProducts(field))) {
        return Fail("could not record the live probe textures");
      }
      if (endpoint && g_session.hold_probes) {
        auto& frozen_endpoint = dispatches_ == 0 ? frozen_start_probes_ : frozen_end_probes_;
        if (!frozen_endpoint.Record(device_, list, {&frozen_[0], &frozen_[1], &frozen_[2]})) {
          return Fail("could not record the frozen live probe textures");
        }
      }
      push.sampling[1] = dispatches_;
    } else {
      count = std::min({end - first - samples_, 64u, kMaxRaysPerDispatch / pixels_});
      push.sampling = {g_session.seeds[batch_], first + samples_, count, batch_};
    }
    if (!dispatches_) first_dispatch_frame_ = in.frame;
    last_dispatch_frame_ = in.frame;
    ++dispatches_;
  }
  const plume::RenderBufferBarrier buffers[] = {{output_.get(), Access::READ | Access::WRITE},
                                                {sums_.get(), Access::READ | Access::WRITE},
                                                {source_pixels_.get(), Access::READ}};
  const plume::RenderTextureBarrier input{signal.texture.get(), Layout::GENERAL};
  list.barriers(Barrier::COMPUTE, buffers, 3, &input, 1);
  list.setComputePipelineLayout(layout_.get());
  list.setComputeDescriptorSet(heap_.texture_set(), rules::kTextureSet);
  list.setComputeDescriptorSet(heap_.texture_set(), rules::kTextureMsSet);
  list.setComputeDescriptorSet(heap_.sampler_set(), rules::kSamplerSet);
  list.setComputeDescriptorSet(set.get(), rules::kPassSet);
  list.setComputeDescriptorSet(cars_.View().set, rules::kSceneSet);
  list.setPipeline(pipeline_[in.multisampled].get());
  list.setComputePushConstants(0, &push, 0, sizeof(push));
  list.dispatch(rules::Groups(crop[2]), rules::Groups(crop[3]), 1);
  recorded_ = true;
  frames_.Retire(std::move(set));

  if (source) {
    const plume::RenderBufferBarrier copies[] = {{output_.get(), Access::READ}, {source_pixels_.get(), Access::WRITE}};
    list.barriers(Barrier::COPY, copies, 2, nullptr, 0);
    list.copyBufferRegion(plume::RenderBufferReference(source_pixels_.get(), 0),
                           plume::RenderBufferReference(output_.get(), 0), source_bytes_);
    Readback(list, source_bytes_);
  } else if (live_mean) {
    if (dispatches_ == g_session.live_wanted) Readback(list, stage_bytes_ + live_bytes);
  } else {
    samples_ += count;
    if (first + samples_ == end) {
      samples_ = 0;
      if (++batch_ == kBatches) Readback(list, stage_bytes_);
    }
  }
}

void Pass::Impl::Present(uint64_t tag) {
  const std::lock_guard lock(g_mutex);
  if (!Active()) {
    if (output_) Release();
    return;
  }
  if (serial_ != g_session.serial) {
    Release();
    serial_ = g_session.serial;
  }
  if (!g_session.source && !selection_.selected && g_session.error.empty()) {
    const auto action = selection_.Present((tag & capture::kTagCapture) != 0, tag & capture::kTagUpdateMask, g_session.offset);
    if (action == SourceSelection::Action::kGap) return Fail("the source take did not contain consecutive running updates");
    if (action == SourceSelection::Action::kSelect) {
      if (!candidate_error_.empty()) return Fail(std::move(candidate_error_));
      if (!work_ || !recorded_) return Fail("the selected capture update did not render a bounce crop");
      g_session.source_update = selection_.last_update;
    } else if (work_ || !candidate_error_.empty()) {
      // A non-take frame at the offset may still have GPU work in flight.
      // Retire that candidate's buffers so the next frame can record immediately.
      ReleaseBuffers();
      candidate_error_.clear();
    }
  }
  if (g_session.live_wanted || g_session.complete != g_session.wanted) ++presents_;
  recorded_ = false;
  Drain();
}

Pass::Pass(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, const CarRtScene& cars)
    : impl_(std::make_unique<Impl>(device, frames, heap, passes, cars)) {}
Pass::~Pass() = default;
void Pass::BindLiveProbes(plume::RenderBuffer& rows, uint64_t frame) { impl_->BindLiveProbes(rows, frame); }
void Pass::Record(plume::RenderCommandList& list, const GiPixel::Inputs& in, const rules::Push& push,
                  uint32_t width, uint32_t height, const HostImage& signal, const GiField& field,
                  const RtWorldFrame& world, const CityHitScene& hit, plume::RenderBuffer& rows) {
  impl_->Record(list, in, push, width, height, signal, field, world, hit, rows);
}
void Pass::BeginApply(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                      Layout layout, uint32_t width, uint32_t height, uint32_t scale, uint32_t samples, uint64_t frame, bool composite) {
  impl_->BeginApply(list, texture, format, layout, width, height, scale, samples, frame, composite);
}
void Pass::EndApply(plume::RenderCommandList& list, const denoiser::Plan& plan, const denoiser::Outcome& outcome) {
  impl_->EndApply(list, plan, outcome);
}
void Pass::Present(uint64_t tag) { impl_->Present(tag); }

}  // namespace mcla::gpu::denoiser_reference

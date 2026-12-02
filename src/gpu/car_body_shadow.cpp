#include "car_body_shadow.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <rex/logging/log_category.h>

#include "car_body_decal_link.h"
#include "car_rt_scene.h"
#include "city_rt_rules.h"
#include "cpu_timing.h"
#include "device.h"
#include "exit_fast.h"
#include "host_shaders.h"
#include "pass_timing.h"
#include "settings/larecomp_settings.h"
#include "upload.h"

namespace mcla::gpu::car_body_shadow {
namespace {

constexpr auto kFormat = plume::RenderFormat::R16G16_FLOAT;
constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
constexpr size_t kHandoffs = size_t(DecalHandoff::kApplied) + 1;
std::array<std::atomic<uint64_t>, kHandoffs> handoffs{};

void ReportHandoffs() {
  std::array<uint64_t, kHandoffs> count{};
  for (size_t i = 0; i < count.size(); ++i) count[i] = handoffs[i].exchange(0, std::memory_order_relaxed);
  if (std::all_of(count.begin(), count.end(), [](uint64_t n) { return n == 0; })) return;
  REXLOG_INFO("[gpu] car body decal handoff: {} replaced, {} original by setting, {} without a draw key, "
              "{} without a collected body, {} ambiguous, {} without an applied submission",
              count[size_t(DecalHandoff::kApplied)], count[size_t(DecalHandoff::kStock)],
              count[size_t(DecalHandoff::kNoKey)], count[size_t(DecalHandoff::kNoBody)],
              count[size_t(DecalHandoff::kAmbiguous)], count[size_t(DecalHandoff::kNotSubmitted)]);
}

bool TraceSelected() {
  const auto choice = city_rt::ParseChoice(larecomp::settings::mcla_gpu_rt_shadows.Get());
  return city_rt::LevelForRung(gpu_class::Current(), gpu_class::CurrentRtTier(), choice) != city_rt::Level::kOff;
}

TraceBounds MeshBounds(const car_rt_instances::ViewBox& box) {
  return {{box.min[0], box.min[1], box.min[2]},
          {box.max[0], box.max[1], box.max[2]}, box.valid && box.complete};
}

TraceBounds InTraceView(const Box& box, const CarRtView& view) {
  TraceBounds bounds{{}, {}, true};
  for (int axis = 0; axis < 3; ++axis) {
    const auto& camera = view.camera_view.m;
    double center = camera[3][axis], radius = 0.0;
    for (int world = 0; world < 3; ++world) center += box.center[world] * camera[world][axis];
    for (int side = 0; side < 3; ++side) {
      double projection = 0.0;
      for (int world = 0; world < 3; ++world) projection += box.axis[side][world] * camera[world][axis];
      radius += std::abs(projection) * box.half[side];
    }
    if (axis == 2 && view.camera_flip_z) center = -center;
    bounds.low[axis] = float(center - radius);
    bounds.high[axis] = float(center + radius);
  }
  return bounds;
}

struct Instance {
  float rect[4];
  float center[4];
  float right[4];
  float up[4];
  float back[4];
};

Vec3 ViewVector(const temporal::Mat4& camera, const Vec3& value, bool position) {
  Vec3 result{};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      result[r] += float(camera.m[r][c]) * (value[c] - (position ? float(camera.m[3][c]) : 0.0f));
    }
  }
  result[2] = -result[2];
  return result;
}

bool Project(const Box& box, const temporal::Mat4& camera, const AoPush& base, const Vec3& sun, Instance* instance) {
  const Vec3 center = ViewVector(camera, box.center, true);
  const auto right = ViewVector(camera, box.axis[0], false);
  const auto up = ViewVector(camera, box.axis[1], false);
  const auto back = ViewVector(camera, box.axis[2], false);
  const float local_sun = Dot(sun, box.axis[1]);
  const bool casts = sun[1] > kBodySunStart && local_sun > kBodyLocalSunStart;
  const float rise = std::clamp((sun[1] - kBodyTrimSunStart) / (kBodyTrimSunEnd - kBodyTrimSunStart), 0.0f, 1.0f);
  const float low_sun = 1.0f - rise * rise * (3.0f - 2.0f * rise);
  const float trim = box.half[1] * kBodyGrazingTrim * low_sun;
  const float inset = kBodyGrazingInset * low_sun;
  const float cast_height = box.half[1] - trim;
  const float reach = casts ? std::min(kBodyCastReach, (kBodyReceiverDrop + 2.0f * cast_height) / local_sun) : 0.0f;
  const Vec3 shift = ViewVector(camera, {-sun[0] * reach, -sun[1] * reach, -sun[2] * reach}, false);
  Vec3 lo, hi;
  for (int c = 0; c < 3; ++c) {
    // The sky term only reaches the neighbourhood of the bottom face.
    const float sky_pad = std::abs(right[c]) * (box.half[0] + kBodySkyReach) +
                          std::abs(back[c]) * (box.half[2] + kBodySkyReach);
    const float sky_top = up[c] * (-box.half[1] + kBodyReceiverAboveFloor);
    const float sky_bottom = up[c] * (-box.half[1] - kBodySkyReach);
    lo[c] = center[c] - sky_pad + std::min(sky_bottom, sky_top);
    hi[c] = center[c] + sky_pad + std::max(sky_bottom, sky_top);
    if (casts) {
      // Sweep only the trimmed box over the range where its cast can contribute.
      const float cast_pad = std::abs(right[c]) * (box.half[0] - inset) + std::abs(up[c]) * cast_height +
                             std::abs(back[c]) * (box.half[2] - 0.5f * inset);
      const float cast_center = center[c] - up[c] * trim;
      lo[c] = std::min(lo[c], cast_center - cast_pad + std::min(shift[c], 0.0f));
      hi[c] = std::max(hi[c], cast_center + cast_pad + std::max(shift[c], 0.0f));
    }
    instance->center[c] = center[c];
    instance->right[c] = right[c];
    instance->up[c] = up[c];
    instance->back[c] = back[c];
  }
  if (hi[2] <= 0.05f) return false;
  for (int c = 0; c < 2; ++c) {
    const float near_depth = std::max(lo[2], 0.05f);
    const float low = lo[c] / (base.lens[c] * (lo[c] < 0 ? near_depth : hi[2]));
    const float high = hi[c] / (base.lens[c] * (hi[c] > 0 ? near_depth : hi[2]));
    if (low >= 1.0f || high <= -1.0f) return false;
    instance->rect[c] = std::max(low, -1.0f);
    instance->rect[c + 2] = std::min(high, 1.0f);
  }
  instance->right[3] = box.half[0];
  instance->up[3] = box.half[1];
  instance->back[3] = box.half[2];
  return true;
}

}  // namespace

void Pass::BeginFrame(bool car_trace_available) {
  using namespace larecomp::settings;
  const bool player = mcla_gpu_car_shadow_map.Get() != "off";
  const bool other = mcla_gpu_traffic_shadows.Get() != "off";
  settings_ = SelectSettings(player, other, car_trace_available && TraceSelected(),
                             mcla_gpu_skip_car_body_decal.Get(), mcla_gpu_use_game_car_body_decal.Get());
  // Decal draws may be queued before the renderer sees the live setting.
  // Keep their keys available while either row can take over on this device.
  capture_decal_keys.store(car_trace_available && (player || other), std::memory_order_relaxed);
  if (active()) {
    [[maybe_unused]] static const bool registered = larecomp::exitfast::AddFlush("car body decal handoff", &ReportHandoffs);
  }
  applied_ = false;
  bodies_.clear();
  coverage_.clear();
}

void Pass::Shutdown(HostPasses& passes) {
  capture_decal_keys.store(false, std::memory_order_relaxed);
  ReportHandoffs();
  passes.ReleaseImage(visibility_);
  for (int i = 0; i < 2; ++i) {
    pipeline_[i].reset();
    pixel_[i].reset();
  }
  vertex_.reset();
  layout_.reset();
  listed_ = false;
}

bool Pass::SkipDecal(uint32_t key) {
  if (settings_.skip) return true;
  if (!active()) return false;
  const DecalHandoff handoff = Handoff(coverage_, key, applied_);
  handoffs[size_t(handoff)].fetch_add(1, std::memory_order_relaxed);
  return handoff == DecalHandoff::kApplied;
}

bool Pass::PrepareShaders(HostPasses& passes) {
  if (!layout_) layout_ = passes.CreateLayout(sizeof(AoPush), "car body shadow layout", true);
  if (!vertex_) {
    const auto vs = MCLA_GPU_HOST_SHADER_BLOB(car_body_shadow_vs);
    vertex_ = passes.CreateShader(vs.data, vs.size, vs.name);
  }
  if (!pixel_[0]) {
    const auto ps = MCLA_GPU_HOST_SHADER_BLOB(car_body_shadow_ps);
    pixel_[0] = passes.CreateShader(ps.data, ps.size, ps.name);
  }
  if (!pixel_[1]) {
    const auto ps = MCLA_GPU_HOST_SHADER_BLOB(car_body_shadow_ms_ps);
    pixel_[1] = passes.CreateShader(ps.data, ps.size, ps.name);
  }
  return layout_ && vertex_ && pixel_[0] && pixel_[1];
}

std::unique_ptr<plume::RenderPipeline> Pass::MakePipeline(Device& device, uint32_t i) {
  const plume::RenderInputSlot slot(0, sizeof(Instance), plume::RenderInputSlotClassification::PER_INSTANCE_DATA);
  constexpr auto float4 = plume::RenderFormat::R32G32B32A32_FLOAT;
  const plume::RenderInputElement attributes[] = {
      {"TEXCOORD", 0, 0, float4, 0, offsetof(Instance, rect)},
      {"TEXCOORD", 1, 1, float4, 0, offsetof(Instance, center)},
      {"TEXCOORD", 2, 2, float4, 0, offsetof(Instance, right)},
      {"TEXCOORD", 3, 3, float4, 0, offsetof(Instance, up)},
      {"TEXCOORD", 4, 4, float4, 0, offsetof(Instance, back)},
  };
  auto blend = plume::RenderBlendDesc::Copy();
  blend.blendEnabled = true;
  blend.srcBlend = blend.dstBlend = plume::RenderBlend::ONE;
  blend.blendOp = plume::RenderBlendOperation::MIN;
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = layout_.get();
  desc.vertexShader = vertex_.get();
  desc.pixelShader = pixel_[i].get();
  desc.inputSlots = &slot;
  desc.inputSlotsCount = 1;
  desc.inputElements = attributes;
  desc.inputElementsCount = uint32_t(std::size(attributes));
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.depthClipEnabled = true;
  desc.multisampling.sampleCount = plume::RenderSampleCount::COUNT_1;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.fillMode = plume::RenderFillMode::SOLID;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = kFormat;
  desc.renderTargetBlend[0] = blend;
  return device.CreateGraphicsPipeline(desc, "car body shadows");
}

void Pass::ListPrecache(Device& device, HostPasses& passes) {
  using namespace larecomp::settings;
  const Settings settings = SelectSettings(mcla_gpu_car_shadow_map.Get() != "off",
      mcla_gpu_traffic_shadows.Get() != "off", TraceSelected(),
      mcla_gpu_skip_car_body_decal.Get(), mcla_gpu_use_game_car_body_decal.Get());
  if (!settings.Active() || !PrepareShaders(passes)) return;
  for (uint32_t i = 0; i < 2; ++i) {
    passes.precache().Add(HostPrecache::Key(HostPrecache::kCarBodyShadows, i), "car body shadows",
                          [this, &device, i] { return MakePipeline(device, i); });
  }
  listed_ = true;
}

bool Pass::EnsurePipeline(Device& device, HostPasses& passes, bool multisampled) {
  const uint32_t i = multisampled ? 1 : 0;
  if (pipeline_[i]) return true;
  auto& precache = passes.precache();
  if (!listed_) {
    if (!PrepareShaders(passes)) return false;
    std::vector<HostPrecache::Item> items;
    for (uint32_t j = 0; j < 2; ++j) {
      items.push_back({HostPrecache::Key(HostPrecache::kCarBodyShadows, j), "car body shadows",
                       [this, &device, j] { return MakePipeline(device, j); }});
    }
    precache.AddLive("car body shadows", std::move(items));
    listed_ = true;
  }
  const auto key = HostPrecache::Key(HostPrecache::kCarBodyShadows, i);
  if (!precache.Ready(key)) return false;
  pipeline_[i] = precache.Acquire(key, "car body shadows", [] { return nullptr; });
  return pipeline_[i] != nullptr;
}

uint32_t Pass::Record(Device& device, HostPasses& passes, UploadRing& upload, PassTiming& timing,
                      plume::RenderCommandList& list, uint32_t frame_slot, const AoPush& base,
                      const temporal::Mat4& view_inverse, const Vec3& to_sun, uint32_t stencil, uint32_t material,
                      const CarRtView& traced_cars, uint32_t traced_car_sun, float traced_sky_range,
                      uint32_t width, uint32_t height, bool multisampled) {
  if (!active() || traced_car_sun == kNoSlot || !traced_cars.valid) return kNoSlot;
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kCarBodyShadow);
  const Vec3 eye = {float(view_inverse.m[3][0]), float(view_inverse.m[3][1]), float(view_inverse.m[3][2])};
  car_model_walk::ReadBodyShadows(settings_, eye, bodies_);
  if (bodies_.empty()) return kNoSlot;
  std::sort(bodies_.begin(), bodies_.end(), [](const Body& a, const Body& b) { return a.decal_key < b.decal_key; });
  coverage_.clear();
  constexpr size_t kMaxTraces = 1 + car_rt_instances::kMaxCars;
  std::array<TraceBounds, kMaxTraces> traces{};
  traces[0] = MeshBounds(traced_cars.player_box);
  const size_t other_count = traced_cars.boxes ? std::min<size_t>(traced_cars.box_count, kMaxTraces - 1) : 0u;
  for (size_t i = 0; i < other_count; ++i) traces[i + 1] = MeshBounds(traced_cars.boxes[i]);
  const std::span<const TraceBounds> trace_boxes(traces.data(), 1 + other_count);
  std::vector<size_t> matches;
  matches.reserve(bodies_.size());
  std::array<uint32_t, kMaxTraces> claims{};
  for (const Body& body : bodies_) {
    const size_t match = MatchTraceBounds(InTraceView(body.box, traced_cars), trace_boxes);
    matches.push_back(match);
    if (match != kNoTraceMatch) ++claims[match];
    coverage_.push_back({body.decal_key, body.owned});
  }
  const auto bytes = uint32_t(bodies_.size() * sizeof(Instance));
  const UploadSpan vertices = upload.Allocate(frame_slot, bytes, 16);
  if (!vertices) return kNoSlot;
  uint32_t count = 0;
  for (size_t i = 0; i < bodies_.size(); ++i) {
    const Body& body = bodies_[i];
    const uint32_t key = body.decal_key;
    const size_t match = matches[i];
    if (!key || match == kNoTraceMatch || claims[match] != 1u ||
        (i > 0 && coverage_[i - 1].key == key) ||
        (i + 1 < coverage_.size() && coverage_[i + 1].key == key)) continue;
    Instance instance{};
    if (body.owned && Project(body.box, view_inverse, base, to_sun, &instance)) {
      std::memcpy(vertices.cpu + count * sizeof(Instance), &instance, sizeof(instance));
      coverage_[i].submitted = true;
      ++count;
    }
  }
  if (!count || !EnsurePipeline(device, passes, multisampled) ||
      !passes.EnsureImage(visibility_, width, height, kFormat, "car body visibility")) {
    return kNoSlot;
  }
  AoPush push = base;
  push.slots[2] = stencil;
  push.slots2[0] = material;
  push.slots2[1] = traced_car_sun;
  push.extra[0] = traced_sky_range;
  push.sizes[0] = float(width);
  push.sizes[1] = float(height);
  const auto sun = ViewVector(view_inverse, to_sun, false);
  for (int c = 0; c < 3; ++c) push.light[c] = sun[c];
  push.light[3] = to_sun[1];

  timing.Mark(&list, "car body shadows");
  list.barriers(plume::RenderBarrierStage::GRAPHICS, plume::RenderTextureBarrier(visibility_.texture.get(), plume::RenderTextureLayout::COLOR_WRITE));
  list.setFramebuffer(visibility_.framebuffer.get());
  list.clearColor(0, plume::RenderColor(1.0f, 1.0f, 1.0f, 1.0f));
  passes.Bind(&list, layout_.get());
  list.setPipeline(pipeline_[multisampled ? 1 : 0].get());
  list.setViewports(plume::RenderViewport(0, 0, float(width), float(height)));
  list.setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
  const plume::RenderInputSlot slot(0, sizeof(Instance), plume::RenderInputSlotClassification::PER_INSTANCE_DATA);
  const plume::RenderVertexBufferView view(vertices.reference(), bytes);
  list.setVertexBuffers(0, &view, 1, &slot);
  list.setGraphicsPushConstants(0, &push, 0, sizeof(push));
  list.drawInstanced(6, count, 0, 0);
  if (cpu_timing::Enabled()) cpu_timing::NoteCarBodyDraw();
  list.setFramebuffer(nullptr);
  list.barriers(plume::RenderBarrierStage::GRAPHICS, plume::RenderTextureBarrier(visibility_.texture.get(), plume::RenderTextureLayout::SHADER_READ));
  visibility_.layout = plume::RenderTextureLayout::SHADER_READ;
  timing.Mark(&list, "after car body shadows");
  return visibility_.slot;
}

}  // namespace mcla::gpu::car_body_shadow

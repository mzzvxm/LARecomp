// MCLA GPU renderer -- post-cloud / post-mirror window raindrop replay pass (see glass_rain.h).

#include "glass_rain.h"

#include <cmath>
#include <cstring>
#include <format>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "device.h"
#include "frame.h"
#include "pass_timing.h"
#include "temporal_identities.h"
#include "upload.h"

#if defined(LARECOMP_GPU_HAS_D3D12)
#include "glass_rain_vs.hlsl.dxil.h"
#include "glass_rain_ps.hlsl.dxil.h"
#endif
#if defined(LARECOMP_GPU_HOST_SPIRV)
#include "glass_rain_vs.hlsl.spirv.h"
#include "glass_rain_ps.hlsl.spirv.h"
#endif
#include "host_shaders.h"

namespace mcla::gpu {

namespace {

constexpr const char* kPrefix = "[glass rain]";
constexpr plume::RenderFormat kColourFormat = plume::RenderFormat::R16G16B16A16_FLOAT;
constexpr plume::RenderFormat kDepthFormat = plume::RenderFormat::D32_FLOAT_S8_UINT;
constexpr uint8_t kWriteRgb = uint8_t(plume::RenderColorWriteEnable::RED) |
                              uint8_t(plume::RenderColorWriteEnable::GREEN) |
                              uint8_t(plume::RenderColorWriteEnable::BLUE);
constexpr size_t kMaxCapturedDraws = 64;

struct GlassRainDrawGpu {
  float clip_row0[4];
  float clip_row1[4];
  float clip_row2[4];
  float clip_row3[4];
  float world_row0[4];
  float world_row1[4];
  float world_row2[4];
  float obj_row0[4];
  float obj_row1[4];
  float obj_row2[4];
  float cam_pos[4];
  float sun[4];
  float light[4];
  float rain0[4];
  float rain1[4];
  float pt0_pos[4];
  float pt0_col[4];
  float pt1_pos[4];
  float pt1_col[4];
};
static_assert(sizeof(GlassRainDrawGpu) == 304);

car_shadow_map::PositionKind KindOf(plume::RenderFormat format) {
  switch (format) {
    case plume::RenderFormat::R32G32B32_FLOAT:
    case plume::RenderFormat::R32G32B32A32_FLOAT:
      return car_shadow_map::PositionKind::kFloat3;
    case plume::RenderFormat::R16G16B16A16_FLOAT:
      return car_shadow_map::PositionKind::kHalf4;
    default:
      return car_shadow_map::PositionKind::kNone;
  }
}

bool IsTriangles(plume::RenderPrimitiveTopology topology) {
  return topology == plume::RenderPrimitiveTopology::TRIANGLE_LIST ||
         topology == plume::RenderPrimitiveTopology::TRIANGLE_STRIP;
}

}  // namespace

void GlassRainPass::Initialize(Device& device, FrameRing& frames, HostPasses& passes,
                               EdramTargets& edram, PassTiming& pass_timing) {
  device_ = &device;
  frames_ = &frames;
  passes_ = &passes;
  edram_ = &edram;
  pass_timing_ = &pass_timing;

  plume::RenderPipelineLayoutBuilder builder;
  builder.begin(/*isLocal=*/false, /*allowInputLayout=*/true);
  if (ActiveBackend() == Backend::kD3D12) {
    builder.addRootDescriptor(0, 4, plume::RenderRootDescriptorType::CONSTANT_BUFFER);
  } else {
    builder.addPushConstant(0, 4, sizeof(uint64_t),
                            plume::RenderShaderStageFlag::VERTEX | plume::RenderShaderStageFlag::PIXEL);
  }
  builder.end();
  layout_ = device_->CreatePipelineLayout(builder, "glass rain layout");

  const HostShaderBlob vs = MCLA_GPU_HOST_SHADER_BLOB(glass_rain_vs);
  const HostShaderBlob ps = MCLA_GPU_HOST_SHADER_BLOB(glass_rain_ps);
  vertex_shader_ = device_->CreateShader(vs.data, vs.size, "main", vs.name);
  pixel_shader_ = device_->CreateShader(ps.data, ps.size, "main", ps.name);
  if (!layout_ || !vertex_shader_ || !pixel_shader_) {
    REXLOG_ERROR("{} failed to create shaders or pipeline layout", kPrefix);
    layout_.reset();
    vertex_shader_.reset();
    pixel_shader_.reset();
    ready_ = false;
    return;
  }
  ready_ = true;
}

void GlassRainPass::Shutdown() {
  pipelines_.clear();
  failed_.clear();
  vertex_shader_.reset();
  pixel_shader_.reset();
  layout_.reset();
  draws_.clear();
  ready_ = false;
  armed_ = false;
}

void GlassRainPass::BeginFrame() {
  draws_.clear();
  armed_ = false;
}

bool GlassRainPass::CaptureDraw(const CaptureInput& in) {
  if (!ready_ || !in.geometry || draws_.size() >= kMaxCapturedDraws) return false;
  if (in.paint_constants.rain0[0] <= 0.001f || in.paint_constants.pt1_col[3] <= 0.001f) return false;
  const auto kind = KindOf(in.position_format);
  if (kind == car_shadow_map::PositionKind::kNone) return false;
  if (!IsTriangles(in.geometry->topology)) return false;
  if (in.position_slot >= in.geometry->slot_count || in.position_stride == 0) return false;
  const plume::RenderVertexBufferView& vb = in.geometry->vertex_views[in.position_slot];
  if (!vb.buffer.ref || vb.size <= in.position_offset) return false;
  if (!temporal::Finite(in.model_to_world) || !temporal::Finite(in.model_to_clip) ||
      !temporal::Finite(in.palette)) {
    return false;
  }

  CapturedDraw out{};
  out.geometry = *in.geometry;
  out.position_slot = in.position_slot;
  out.position_offset = in.position_offset;
  out.position_stride = in.position_stride;
  out.position_kind = kind;
  out.viewport = in.viewport;

  // Fold SharedConstants pos_scale / pos_offset (viewport NDC transform + ultrawide + TAA/DLSS jitter)
  // directly into the 4x4 clip matrix (row-vector convention: clip = [p 1] * M, so column c is M[r][c]).
  for (int r = 0; r < 4; ++r) {
    const double cx = in.model_to_clip.m[r][0];
    const double cy = in.model_to_clip.m[r][1];
    const double cz = in.model_to_clip.m[r][2];
    const double cw = in.model_to_clip.m[r][3];
    out.clip_row0[r] = float(cx * double(in.pos_scale[0]) + cw * double(in.pos_offset[0]));
    out.clip_row1[r] = float(cy * double(in.pos_scale[1]) + cw * double(in.pos_offset[1]));
    out.clip_row2[r] = float(cz * double(in.pos_scale[2]) + cw * double(in.pos_offset[2]));
    out.clip_row3[r] = float(cw);

    out.world_row0[r] = float(in.model_to_world.m[r][0]);
    out.world_row1[r] = float(in.model_to_world.m[r][1]);
    out.world_row2[r] = float(in.model_to_world.m[r][2]);

    out.obj_row0[r] = float(in.palette.m[r][0]);
    out.obj_row1[r] = float(in.palette.m[r][1]);
    out.obj_row2[r] = float(in.palette.m[r][2]);
  }

  out.cam_pos[0] = in.cam_pos[0];
  out.cam_pos[1] = in.cam_pos[1];
  out.cam_pos[2] = in.cam_pos[2];
  out.cam_pos[3] = in.inv_color_exp_bias;

  std::memcpy(out.sun, in.paint_constants.sun, sizeof(out.sun));
  std::memcpy(out.light, in.paint_constants.light, sizeof(out.light));
  std::memcpy(out.rain0, in.paint_constants.rain0, sizeof(out.rain0));
  out.rain1[0] = in.paint_constants.rain1[0];      // rain_size
  out.rain1[1] = in.paint_constants.pt1_col[3];    // rain_window_density
  out.rain1[2] = in.is_interior ? 1.0f : 0.0f;
  out.rain1[3] = in.paint_constants.rain1[3];      // debug_view
  std::memcpy(out.pt0_pos, in.paint_constants.pt0_pos, sizeof(out.pt0_pos));
  std::memcpy(out.pt0_col, in.paint_constants.pt0_col, sizeof(out.pt0_col));
  std::memcpy(out.pt1_pos, in.paint_constants.pt1_pos, sizeof(out.pt1_pos));
  std::memcpy(out.pt1_col, in.paint_constants.pt1_col, sizeof(out.pt1_col));

  draws_.push_back(out);
  return true;
}

void GlassRainPass::OnResolve(const ResolveCache::Summary& summary) {
  if (!ready_ || draws_.empty() || !summary.depth_copy) return;
  const uint32_t samples = temporal::MainDepthSamples(summary.source_key);
  if (temporal::IsPauseView(samples) ||
      (summary.dest_address == kTriggerDestination && temporal::IsPlayView(samples))) {
    armed_ = true;
  }
}

plume::RenderPipeline* GlassRainPass::GetOrCreatePipeline(const PipelineKey& key) {
  if (auto it = pipelines_.find(key); it != pipelines_.end()) {
    return it->second.get();
  }
  if (failed_.count(key) != 0 || !ready_ || !device_) {
    return nullptr;
  }

  plume::RenderGraphicsPipelineDesc desc{};
  desc.pipelineLayout = layout_.get();
  desc.vertexShader = vertex_shader_.get();
  desc.pixelShader = pixel_shader_.get();
  desc.primitiveTopology = static_cast<plume::RenderPrimitiveTopology>(key.topology);
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.fillMode = plume::RenderFillMode::SOLID;
  desc.depthClipEnabled = true;

  desc.depthEnabled = true;
  desc.depthWriteEnabled = false;
  desc.depthFunction = plume::RenderComparisonFunction::GREATER_EQUAL;
  desc.depthTargetFormat = kDepthFormat;

  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = kColourFormat;
  desc.renderTargetBlend[0].blendEnabled = true;
  desc.renderTargetBlend[0].srcBlend = plume::RenderBlend::SRC_ALPHA;
  desc.renderTargetBlend[0].dstBlend = plume::RenderBlend::INV_SRC_ALPHA;
  desc.renderTargetBlend[0].blendOp = plume::RenderBlendOperation::ADD;
  desc.renderTargetBlend[0].srcBlendAlpha = plume::RenderBlend::ZERO;
  desc.renderTargetBlend[0].dstBlendAlpha = plume::RenderBlend::ONE;
  desc.renderTargetBlend[0].blendOpAlpha = plume::RenderBlendOperation::ADD;
  desc.renderTargetBlend[0].renderTargetWriteMask = kWriteRgb;

  desc.multisampling.sampleCount = key.samples;
  desc.multisampling.sampleLocationsEnabled = false;

  plume::RenderInputSlot slot(0, key.stride);
  const plume::RenderFormat fmt =
      (key.pos_kind == uint8_t(car_shadow_map::PositionKind::kHalf4))
          ? plume::RenderFormat::R16G16B16A16_FLOAT
          : plume::RenderFormat::R32G32B32_FLOAT;
  plume::RenderInputElement elem("POSITION", 0, 0, fmt, 0, 0);
  desc.inputSlots = &slot;
  desc.inputSlotsCount = 1;
  desc.inputElements = &elem;
  desc.inputElementsCount = 1;

  const std::string name = std::format("glass rain (kind={}, topo={}, stride={}, {}x)",
                                       key.pos_kind, key.topology, key.stride, key.samples);
  auto pipe = device_->CreateGraphicsPipeline(desc, name.c_str());
  if (!pipe) {
    REXLOG_ERROR("{} failed to create pipeline '{}'", kPrefix, name);
    failed_.insert(key);
    return nullptr;
  }
  return (pipelines_[key] = std::move(pipe)).get();
}

bool GlassRainPass::Record(plume::RenderCommandList* list, EdramTargets::Target* colour,
                           EdramTargets::Target* depth, UploadRing* upload, uint32_t slot) {
  armed_ = false;
  if (!ready_ || !list || !colour || !depth || !upload || draws_.empty()) {
    return false;
  }

  edram_->Transition(list, *colour, plume::RenderTextureLayout::COLOR_WRITE);
  edram_->Transition(list, *depth, plume::RenderTextureLayout::DEPTH_WRITE);
  EdramTargets::Target* only[1] = {colour};
  plume::RenderFramebuffer* framebuffer = edram_->Framebuffer(only, 1, depth);
  if (!framebuffer) {
    return true;
  }

  pass_timing_->Mark(list, "glass rain");
  list->setFramebuffer(framebuffer);
  const plume::RenderRect scissor(0, 0, int32_t(colour->scale.Edge(colour->width)),
                                  int32_t(colour->scale.Edge(colour->height)));
  list->setScissors(&scissor, 1);
  list->setGraphicsPipelineLayout(layout_.get());

  for (const CapturedDraw& d : draws_) {
    PipelineKey key{};
    key.pos_kind = uint8_t(d.position_kind);
    key.topology = uint8_t(d.geometry.topology);
    key.samples = uint8_t(colour->host_samples);
    key.stride = uint16_t(d.position_stride);
    plume::RenderPipeline* pipe = GetOrCreatePipeline(key);
    if (!pipe) continue;

    const UploadSpan span = upload->Allocate(slot, sizeof(GlassRainDrawGpu), 256);
    if (!span || !span.cpu) continue;

    GlassRainDrawGpu gpu{};
    std::memcpy(gpu.clip_row0, d.clip_row0, sizeof(gpu.clip_row0));
    std::memcpy(gpu.clip_row1, d.clip_row1, sizeof(gpu.clip_row1));
    std::memcpy(gpu.clip_row2, d.clip_row2, sizeof(gpu.clip_row2));
    std::memcpy(gpu.clip_row3, d.clip_row3, sizeof(gpu.clip_row3));
    std::memcpy(gpu.world_row0, d.world_row0, sizeof(gpu.world_row0));
    std::memcpy(gpu.world_row1, d.world_row1, sizeof(gpu.world_row1));
    std::memcpy(gpu.world_row2, d.world_row2, sizeof(gpu.world_row2));
    std::memcpy(gpu.obj_row0, d.obj_row0, sizeof(gpu.obj_row0));
    std::memcpy(gpu.obj_row1, d.obj_row1, sizeof(gpu.obj_row1));
    std::memcpy(gpu.obj_row2, d.obj_row2, sizeof(gpu.obj_row2));
    std::memcpy(gpu.cam_pos, d.cam_pos, sizeof(gpu.cam_pos));
    std::memcpy(gpu.sun, d.sun, sizeof(gpu.sun));
    std::memcpy(gpu.light, d.light, sizeof(gpu.light));
    std::memcpy(gpu.rain0, d.rain0, sizeof(gpu.rain0));
    std::memcpy(gpu.rain1, d.rain1, sizeof(gpu.rain1));
    std::memcpy(gpu.pt0_pos, d.pt0_pos, sizeof(gpu.pt0_pos));
    std::memcpy(gpu.pt0_col, d.pt0_col, sizeof(gpu.pt0_col));
    std::memcpy(gpu.pt1_pos, d.pt1_pos, sizeof(gpu.pt1_pos));
    std::memcpy(gpu.pt1_col, d.pt1_col, sizeof(gpu.pt1_col));
    std::memcpy(span.cpu, &gpu, sizeof(gpu));

    list->setViewports(&d.viewport, 1);
    list->setPipeline(pipe);
    if (ActiveBackend() == Backend::kD3D12) {
      list->setGraphicsRootDescriptor(span.reference(), 0);
    } else {
      list->setGraphicsPushConstants(0, &span.device_address, 0, sizeof(span.device_address));
    }

    plume::RenderVertexBufferView vb = d.geometry.vertex_views[d.position_slot];
    vb.buffer.offset += d.position_offset;
    vb.size -= d.position_offset;
    const plume::RenderInputSlot vslot(0, d.position_stride);
    list->setVertexBuffers(0, &vb, 1, &vslot);
    if (d.geometry.indexed) {
      list->setIndexBuffer(&d.geometry.index_view);
      list->drawIndexedInstanced(d.geometry.count, 1, 0, d.geometry.base_vertex, 0);
    } else {
      list->drawInstanced(d.geometry.count, 1, d.geometry.base_vertex, 0);
    }
  }

  list->setFramebuffer(nullptr);
  pass_timing_->Mark(list, "after glass rain");
  return true;
}

}  // namespace mcla::gpu

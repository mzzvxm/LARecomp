// MCLA GPU renderer -- light effects fixed to a car. See vehicle_fx_pass.h and vehicle_fx.h.

#include "vehicle_fx_pass.h"

#include <cmath>
#include <cstring>
#include <format>
#include <utility>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "descriptors.h"
#include "device.h"
#include "frame.h"
#include "mirror_overlay_rules.h"
#include "pass_timing.h"
#include "temporal_identities.h"
#include "temporal_math.h"
#include "upload.h"
#include "upscaler_math.h"

#if defined(LARECOMP_GPU_HAS_D3D12)
#include "vehicle_fx_vs.hlsl.dxil.h"
#include "vehicle_fx_ps.hlsl.dxil.h"
#endif
#if defined(LARECOMP_GPU_HOST_SPIRV)
#include "vehicle_fx_vs.hlsl.spirv.h"
#include "vehicle_fx_ps.hlsl.spirv.h"
#endif
#include "host_shaders.h"

namespace mcla::gpu {

namespace {

namespace fx = larecomp::gpu::vehicle_fx;
namespace overlay = mirror_overlay;

constexpr const char* kPrefix = "[car effects]";
constexpr plume::RenderFormat kColourFormat = plume::RenderFormat::R16G16B16A16_FLOAT;  // the main colour as a host texture
constexpr plume::RenderFormat kDepthFormat = plume::RenderFormat::D32_FLOAT_S8_UINT;     // edram.cpp's depth targets
constexpr uint8_t kWriteRgb = uint8_t(plume::RenderColorWriteEnable::RED) | uint8_t(plume::RenderColorWriteEnable::GREEN) |
                              uint8_t(plume::RenderColorWriteEnable::BLUE);
struct Push {
  uint32_t picture = 0;
  uint32_t sampler = 0;
  uint32_t unused[2] = {};
};

HostShaderBlob VertexBlob() { return MCLA_GPU_HOST_SHADER_BLOB(vehicle_fx_vs); }
HostShaderBlob PixelBlob() { return MCLA_GPU_HOST_SHADER_BLOB(vehicle_fx_ps); }

uint32_t Variant(uint32_t samples, bool reverse) { return samples << 1 | (reverse ? 1u : 0u); }

// The body's draw most triangles were drawn like: its matrix is the car's, its viewport and depth test the view's.
const car_frame::Draw* BodyOf(const car_frame::Frame& frame) {
  struct Group {
    const car_frame::Draw* first = nullptr;
    uint64_t indices = 0;
  };
  std::vector<Group> groups;
  for (const car_frame::Draw& d : frame.draws) {
    if (d.part != car_frame::Part::kBody || !d.viewport_known || overlay::DepthTestOf(d.depth_word) == overlay::DepthTest::kNone)
      continue;
    Group* found = nullptr;
    for (Group& g : groups) {
      bool same = true;
      for (int r = 0; r < 4 && same; ++r)
        for (int c = 0; c < 3 && same; ++c)
          same = std::fabs(g.first->model_to_world.m[r][c] - d.model_to_world.m[r][c]) < 1e-3;
      if (same) {
        found = &g;
        break;
      }
    }
    if (!found) {
      if (groups.size() >= 96) continue;
      groups.push_back({&d, 0});
      found = &groups.back();
    }
    found->indices += d.geometry.count;
  }
  const Group* best = nullptr;
  for (const Group& g : groups)
    if (!best || g.indices > best->indices) best = &g;
  return best ? best->first : nullptr;
}

}  // namespace

void VehicleFxPass::Initialize(Device& device, FrameRing& frames, HostPasses& passes, EdramTargets& edram, PassTiming& pass_timing) {
  device_ = &device;
  frames_ = &frames;
  passes_ = &passes;
  edram_ = &edram;
  pass_timing_ = &pass_timing;
  layout_ = passes.CreateLayout(sizeof(Push), "car effects layout", /*vertex_input=*/true);
  const HostShaderBlob vs = VertexBlob();
  const HostShaderBlob ps = PixelBlob();
  vertex_shader_ = passes.CreateShader(vs.data, vs.size, vs.name);
  pixel_shader_ = passes.CreateShader(ps.data, ps.size, ps.name);
  if (!layout_ || !vertex_shader_ || !pixel_shader_) {
    REXLOG_ERROR("{} a shader or the pipeline layout could not be made: no car effects this session", kPrefix);
    layout_.reset();
  }
}

void VehicleFxPass::Shutdown() {
  // The host builder's functions name this object's shaders and layout: stop it first (CarShadowMap::Shutdown).
  if (passes_) {
    passes_->precache().Stop();
    for (HostImage& image : pictures_.images) passes_->ReleaseImage(image);
  }
  pictures_ = {};
  car_ = {};
  held_ = {};
  pipelines_.clear();
  listed_.clear();
  vertex_shader_.reset();
  pixel_shader_.reset();
  layout_.reset();
  wanted_ = armed_ = false;
  device_ = nullptr;
  frames_ = nullptr;
  passes_ = nullptr;
  edram_ = nullptr;
  pass_timing_ = nullptr;
}

bool VehicleFxPass::BeginFrame() {
  armed_ = false;
  // The pause view (photo mode) holds the last published state: the game clock is stopped, so what the car
  // shows is what it showed. Only while the previous frame was a pause view's; the play view is as before.
  const bool pause = pause_seen_;
  pause_seen_ = false;
  wanted_ = layout_ && fx::Global().Take(&car_);
  if (wanted_) {
    held_ = car_;
  } else if (layout_ && pause && held_.asset) {
    car_ = held_;
    wanted_ = true;
  } else {
    car_ = {};
    held_ = {};
  }
  return wanted_;
}

void VehicleFxPass::OnResolve(const ResolveCache::Summary& summary) {
  if (!wanted_ || !summary.depth_copy) return;
  const uint32_t samples = temporal::MainDepthSamples(summary.source_key);
  if (temporal::IsPauseView(samples)) {
    // Photo mode and the pause menu draw the world at 4 samples. Its mid-scene depth copy is not known to
    // land at the play view's destination: any copy of the main depth arms, and the first one is logged.
    pause_seen_ = true;
    armed_ = true;
    if (!pause_logged_) {
      pause_logged_ = true;
      REXLOG_INFO("{} pause view: main depth copy to {:#x}", kPrefix, summary.dest_address);
    }
  } else if (summary.dest_address == kTriggerDestination && temporal::IsPlayView(samples)) {
    armed_ = true;
  }
}

std::unique_ptr<plume::RenderPipeline> VehicleFxPass::MakePipeline(uint32_t samples, bool reverse) const {
  static const plume::RenderInputSlot slot(0, sizeof(fx::OutVertex));
  static const plume::RenderInputElement elements[] = {
      plume::RenderInputElement("POSITION", 0, 0, plume::RenderFormat::R32G32B32A32_FLOAT, 0, 0),
      plume::RenderInputElement("TEXCOORD", 0, 1, plume::RenderFormat::R32G32_FLOAT, 0, 16),
      plume::RenderInputElement("COLOR", 0, 2, plume::RenderFormat::R32G32B32_FLOAT, 0, 24)};
  plume::RenderBlendDesc blend = plume::RenderBlendDesc::Copy();
  blend.blendEnabled = true;
  blend.srcBlend = plume::RenderBlend::ONE;
  blend.dstBlend = plume::RenderBlend::ONE;
  blend.blendOp = plume::RenderBlendOperation::ADD;
  blend.srcBlendAlpha = plume::RenderBlend::ZERO;
  blend.dstBlendAlpha = plume::RenderBlend::ONE;
  blend.blendOpAlpha = plume::RenderBlendOperation::ADD;
  blend.renderTargetWriteMask = kWriteRgb;
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = layout_.get();
  desc.vertexShader = vertex_shader_.get();
  desc.pixelShader = pixel_shader_.get();
  desc.inputSlots = &slot;
  desc.inputSlotsCount = 1;
  desc.inputElements = elements;
  desc.inputElementsCount = 3;
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.multisampling = plume::RenderMultisampling(plume::RenderSampleCounts(samples));
  desc.depthTargetFormat = kDepthFormat;
  desc.depthEnabled = true;
  desc.depthWriteEnabled = false;
  desc.depthFunction = reverse ? plume::RenderComparisonFunction::GREATER_EQUAL : plume::RenderComparisonFunction::LESS_EQUAL;
  desc.depthClipEnabled = true;
  desc.cullMode = plume::RenderCullMode::NONE;  // the sleeve's faces are chosen on the CPU
  desc.fillMode = plume::RenderFillMode::SOLID;
  desc.renderTargetFormat[0] = kColourFormat;
  desc.renderTargetBlend[0] = blend;
  desc.renderTargetCount = 1;
  const std::string name = std::format("car effects ({} samples, {})", samples, reverse ? "greater or equal" : "less or equal");
  return device_->CreateGraphicsPipeline(desc, name.c_str());
}

plume::RenderPipeline* VehicleFxPass::Pipeline(uint32_t samples, bool reverse) {
  const uint32_t variant = Variant(samples, reverse);
  const auto found = pipelines_.find(variant);
  if (found != pipelines_.end()) return found->second.get();
  const uint64_t key = HostPrecache::Key(HostPrecache::kVehicleFx, variant);
  const auto make = [this, samples, reverse] { return MakePipeline(samples, reverse); };
  const std::string name = std::format("car effects ({} samples, {})", samples, reverse ? "greater or equal" : "less or equal");
  bool& listed = listed_[variant];
  if (!listed) {
    // Made in the background when first wanted: nothing drawn until it is.
    listed = true;
    passes_->precache().AddLive("car effects", {{key, name, make}});
    return nullptr;
  }
  if (!passes_->precache().Ready(key)) return nullptr;
  std::unique_ptr<plume::RenderPipeline> made = passes_->precache().Acquire(key, name, make);
  if (!made) return nullptr;
  return (pipelines_[variant] = std::move(made)).get();
}

bool VehicleFxPass::Upload(plume::RenderCommandList* list, const Inputs& in) {
  if (pictures_.uploaded && pictures_.asset == car_.asset) return true;
  pictures_.uploaded = false;
  for (HostImage& image : pictures_.images) passes_->ReleaseImage(image);
  pictures_.images.clear();
  pictures_.asset = car_.asset;
  const auto upload = [&](HostImage& image, const fx::Picture& picture) {
    if (!picture.Whole() || !passes_->EnsureImage(image, picture.width, picture.height, plume::RenderFormat::R8G8B8A8_UNORM,
                                                  "car effect picture", plume::RenderTextureFlags(0)))
      return false;
    const uint64_t row = uint64_t(picture.width) * 4;
    const uint64_t pitch = (row + kTextureCopyPitchAlignment - 1) & ~(kTextureCopyPitchAlignment - 1);
    const UploadSpan span = in.upload->Allocate(in.slot, pitch * picture.height, kTextureCopyOffsetAlignment);
    if (!span || !span.cpu) return false;
    for (uint32_t y = 0; y < picture.height; ++y) std::memcpy(span.cpu + y * pitch, picture.rgba.data() + y * row, row);
    list->barriers(plume::RenderBarrierStage::COPY,
                   plume::RenderTextureBarrier(image.texture.get(), plume::RenderTextureLayout::COPY_DEST));
    list->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(image.texture.get()),
                            plume::RenderTextureCopyLocation::PlacedFootprint(span.buffer, plume::RenderFormat::R8G8B8A8_UNORM,
                                                                              picture.width, picture.height, 1,
                                                                              uint32_t(pitch / 4), span.offset));
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(image.texture.get(), plume::RenderTextureLayout::SHADER_READ));
    image.layout = plume::RenderTextureLayout::SHADER_READ;
    return true;
  };
  pictures_.images.resize(car_.asset->pictures.size());
  for (size_t i = 0; i < pictures_.images.size(); ++i)
    if (!upload(pictures_.images[i], car_.asset->pictures[i])) return false;
  pictures_.uploaded = true;
  return true;
}

void VehicleFxPass::Say(const char* why) {
  if (said_ == why) return;
  said_ = why;
  REXLOG_INFO("{} not drawn: {}", kPrefix, why);
}

bool VehicleFxPass::Record(plume::RenderCommandList* list, const Inputs& in, EdramTargets::Target* colour, EdramTargets::Target* depth) {
  armed_ = false;
  if (!list || !wanted_ || !car_.asset || !in.frame || !in.upload || !passes_ || !edram_ || !pass_timing_) return false;
  if (!colour || !depth || !colour->texture || !depth->texture || colour->host_samples != depth->host_samples ||
      colour->scale != depth->scale) {
    Say("no main colour and depth pair");
    return false;
  }
  const car_frame::Frame& frame = *in.frame;
  // A found car without a decoded camera can still be "valid": zero matrices do not invert.
  temporal::Mat4 view_inverse, projection_inverse;
  if (!frame.valid || !temporal::Finite(frame.view) || !temporal::Finite(frame.view_projection) ||
      !temporal::Inverse(frame.view, &view_inverse) || !temporal::Inverse(frame.view_projection, &projection_inverse)) {
    Say("no player car or camera in the frame");
    return false;
  }
  const car_frame::Draw* body = BodyOf(frame);
  if (!body) {
    Say("no body draw of the player's car");
    return false;
  }
  const bool reverse = overlay::DepthTestOf(body->depth_word) == overlay::DepthTest::kGreaterEqual;
  plume::RenderPipeline* pipeline = Pipeline(colour->host_samples, reverse);
  if (!pipeline) {
    Say("its pipeline is not made yet");
    return false;
  }
  fx::View view;
  const ViewportInfo& vp = body->viewport;
  float jitter_ndc[2] = {};
  upscaler_math::JitterNdcOffset(in.jitter, vp.viewport.width, vp.viewport.height, jitter_ndc);
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      view.body[r][c] = body->model_to_world.m[r][c];
      view.view_projection[r][c] = frame.view_projection.m[r][c];
    }
  for (int k = 0; k < 3; ++k) {
    view.eye[k] = view_inverse.m[3][k];
    view.right[k] = frame.view.m[k][0];
    view.up[k] = frame.view.m[k][1];
    view.ndc_scale[k] = vp.ndc_scale[k];
    view.ndc_offset[k] = vp.ndc_offset[k] + (k < 2 ? jitter_ndc[k] : 0.0f);
  }
  geometry_.Clear();
  fx::Build(*car_.asset, car_.parts, view, geometry_);
  // From here the renderer can draw: what the car goes without in favour of these may go (vehicle_fx.h Feed).
  fx::Global().RendererDraws();
  const size_t total = geometry_.Count();
  if (total == 0) return false;
  if (!Upload(list, in)) {
    Say("its pictures could not be uploaded");
    return true;
  }
  const uint64_t bytes = total * sizeof(fx::OutVertex);
  const UploadSpan span = in.upload->Allocate(in.slot, bytes, 16);
  if (!span || !span.cpu) return true;
  size_t written = 0;
  for (const fx::Batch& batch : geometry_.batches) {
    if (batch.vertices.empty()) continue;
    std::memcpy(span.cpu + written * sizeof(fx::OutVertex), batch.vertices.data(), batch.vertices.size() * sizeof(fx::OutVertex));
    written += batch.vertices.size();
  }

  edram_->Transition(list, *colour, plume::RenderTextureLayout::COLOR_WRITE);
  edram_->Transition(list, *depth, plume::RenderTextureLayout::DEPTH_WRITE);
  EdramTargets::Target* only[1] = {colour};
  plume::RenderFramebuffer* framebuffer = edram_->Framebuffer(only, 1, depth);
  if (!framebuffer) {
    Say("no main framebuffer");
    return true;
  }
  pass_timing_->Mark(list, "car effects");
  list->setFramebuffer(framebuffer);
  const plume::RenderRect scissor(0, 0, int32_t(colour->scale.Edge(colour->width)), int32_t(colour->scale.Edge(colour->height)));
  list->setScissors(&scissor, 1);
  const plume::RenderViewport viewport = car_frame::WorldViewport(*body);  // the effects are in the world, not in the cockpit's depth range
  list->setViewports(&viewport, 1);
  passes_->Bind(list, layout_.get());
  list->setPipeline(pipeline);
  const plume::RenderVertexBufferView vertices(span.reference(), uint32_t(bytes));
  const plume::RenderInputSlot slot(0, sizeof(fx::OutVertex));
  list->setVertexBuffers(0, &vertices, 1, &slot);
  size_t first = 0;
  for (const fx::Batch& batch : geometry_.batches) {
    if (batch.vertices.empty() || batch.picture >= pictures_.images.size()) {
      first += batch.vertices.size();
      continue;
    }
    Push push;
    push.picture = pictures_.images[batch.picture].slot;
    push.sampler = batch.repeat ? kSamplerLinearWrap : kSamplerLinearClamp;
    list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    list->drawInstanced(uint32_t(batch.vertices.size()), 1, uint32_t(first), 0);
    first += batch.vertices.size();
  }
  list->setFramebuffer(nullptr);
  pass_timing_->Mark(list, "after car effects");
  said_.clear();
  if (!logged_) {
    logged_ = true;
    REXLOG_INFO("{} {}: first drawn: {} vertices from {} meshes and {} sprites, {} samples, {}", kPrefix, car_.asset->name, total,
                car_.parts.meshes.size(), car_.parts.sprites.size(), colour->host_samples,
                reverse ? "reverse depth" : "forward depth");
  }
  return true;
}

}  // namespace mcla::gpu

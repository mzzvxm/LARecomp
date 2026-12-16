#include "metal_shader.h"
#include "msaa_plan.h"
#include "precache_queue.h"
#include "texture_upload_stages.h"
#include <plume_metal.h>
#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "overlay_vs.hlsl.spirv.h"
#include "overlay_ps.hlsl.spirv.h"
#include "fullscreen_vs.hlsl.spirv.h"
#include "metal_shader_sample_fixture.spirv.h"
#include "metal_shader_compute_fixture.spirv.h"
#include "metal_shader_bindless_fixture.spirv.h"
#include "metal_shader_sparse_fixture.spirv.h"

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }
using namespace plume;
namespace {
constexpr auto kFormat = RenderFormat::R8G8B8A8_UNORM;
constexpr uint32_t kSize = 64, kPitch = 80, kOffset = 256;

struct Context {
  std::unique_ptr<RenderInterface> api = CreateMetalInterface();
  std::unique_ptr<RenderDevice> device = api ? api->createDevice("") : nullptr;
  std::unique_ptr<RenderCommandQueue> queue = device ? device->createCommandQueue(RenderCommandListType::DIRECT) : nullptr;

  std::unique_ptr<RenderShader> shader(const void* blob, size_t size, bool flip = true, int fault = 0) {
    auto msl = mcla::gpu::metal_shader::Convert(blob, size, "main", kMetalMslVersion, flip);
    if (!msl.error.empty()) { std::fprintf(stderr, "conversion: %s\n", msl.error.c_str()); return {}; }
    if (fault == 1) {
      const auto pos = msl.source.find("_PadResource");
      if (pos == std::string::npos) return {};
      const auto begin = msl.source.rfind('\n', pos), end = msl.source.find('\n', pos);
      if (begin == std::string::npos || end == std::string::npos) return {};
      msl.source.erase(begin + 1, end - begin);
    } else if (fault == 2) {
      const auto pos = msl.source.find("[[buffer(3)]]");
      if (pos == std::string::npos) return {};
      msl.source.replace(pos, 13, "[[buffer(4)]]");
    }
    auto result = device->createShader(msl.source.data(), msl.source.size(), msl.entry.c_str(), RenderShaderFormat::METAL);
    auto* metal = static_cast<MetalShader*>(result.get());
    if (!metal || !metal->library) { std::fprintf(stderr, "library: %s\n", metal ? metal->compileError.c_str() : "no shader"); return {}; }
    auto* entry = metal->createFunction(nullptr, 0);
    if (!entry) { std::fprintf(stderr, "shader entry is unavailable\n"); return {}; }
    entry->release();
    return result;
  }
  bool submit(RenderCommandList* list) {
    auto fence = device->createCommandFence();
    if (!fence) return false;
    list->end();
    queue->executeCommandLists(list, fence.get());
    queue->waitForCommandFence(fence.get());
    return true;
  }
};

std::unique_ptr<RenderPipeline> Graphics(Context& c, const RenderPipelineLayout* layout,
    const RenderShader* vs, const RenderShader* ps, bool vertex_input, uint32_t samples = 1,
    RenderFormat format = kFormat) {
  const RenderInputSlot slot(0, 20);
  const RenderInputElement elements[] = {
      {"POSITION", 0, 0, RenderFormat::R32G32_FLOAT, 0, 0},
      {"TEXCOORD", 0, 1, RenderFormat::R32G32_FLOAT, 0, 8},
      {"COLOR", 0, 2, RenderFormat::R8G8B8A8_UNORM, 0, 16}};
  RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = layout; desc.vertexShader = vs; desc.pixelShader = ps;
  desc.renderTargetFormat[0] = format; desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
  desc.renderTargetCount = 1;
  desc.multisampling.sampleCount = samples;
  if (vertex_input) { desc.inputSlots = &slot; desc.inputSlotsCount = 1; desc.inputElements = elements; desc.inputElementsCount = 3; }
  auto result = c.device->createGraphicsPipeline(desc);
  auto* pipeline = static_cast<MetalGraphicsPipeline*>(result.get());
  if (!pipeline || !pipeline->state.renderPipelineState) return {};
  return result;
}

bool SupportedSamples(Context& c) {
  const uint32_t colours[] = {1, 2};
  const auto fake = [](uint32_t format) { return format == 2 ? 3u : 7u; };
  if (mcla::gpu::precache_queue::SupportsSamples(8, colours, 2, 0, fake) ||
      mcla::gpu::precache_queue::SupportsSamples(4, colours, 2, 0, fake) ||
      mcla::gpu::precache_queue::SupportsSamples(4, colours, 1, 2, fake) ||
      !mcla::gpu::precache_queue::SupportsSamples(2, colours, 2, 0, fake) ||
      mcla::gpu::precache_queue::SupportsSamples(3, colours, 2, 0, fake) ||
      mcla::gpu::precache_queue::SupportsSamples(8, nullptr, 0, 0, fake) ||
      !mcla::gpu::precache_queue::SupportsSamples(4, nullptr, 0, 0, fake)) return false;
  const RenderFormat formats[] = {RenderFormat::R8G8B8A8_UNORM, RenderFormat::R16G16_UNORM,
                                  RenderFormat::R8G8_UNORM, RenderFormat::R16G16B16A16_FLOAT,
                                  RenderFormat::D32_FLOAT_S8_UINT};
  uint32_t common = ~0u;
  auto layout = c.device->createPipelineLayout(RenderPipelineLayoutDesc{});
  auto vs = c.shader(g_fullscreen_vs_spirv, sizeof(g_fullscreen_vs_spirv));
  auto ps = c.shader(g_metal_shader_sample_fixture_spirv, sizeof(g_metal_shader_sample_fixture_spirv));
  if (!layout || !vs || !ps) return false;
  for (const auto format : formats) {
    const uint32_t mask = c.device->getSampleCountsSupported(format);
    std::printf("format=%u supported sample mask=%u\n", unsigned(format), mask);
    common &= mask;
  }
  const uint32_t chosen = mcla::gpu::msaa_plan::LevelWithin(common, 8);
  std::printf("requested 8 samples, selected %u\n", chosen);
  if (!(common & chosen)) return false;
  for (const auto format : formats) {
    const auto flags = format == RenderFormat::D32_FLOAT_S8_UINT
        ? RenderTextureFlag::DEPTH_TARGET : RenderTextureFlag::RENDER_TARGET;
    auto desc = RenderTextureDesc::Texture2D(64, 64, 1, format, flags);
    desc.multisampling.sampleCount = chosen;
    auto image = c.device->createTexture(desc);
    if (!image || !static_cast<MetalTexture*>(image.get())->mtl) return false;
    if (format != RenderFormat::D32_FLOAT_S8_UINT) {
      if (!Graphics(c, layout.get(), vs.get(), ps.get(), false, chosen, format)) return false;
    } else {
      RenderGraphicsPipelineDesc pipeline;
      pipeline.pipelineLayout = layout.get(); pipeline.vertexShader = vs.get();
      pipeline.depthTargetFormat = format; pipeline.depthEnabled = true;
      pipeline.multisampling.sampleCount = chosen;
      auto result = c.device->createGraphicsPipeline(pipeline);
      if (!result || !static_cast<MetalGraphicsPipeline*>(result.get())->state.renderPipelineState) return false;
    }
  }
  return true;
}

bool ReadTarget(Context& c, RenderCommandList* list, RenderTexture* target, RenderBuffer* readback) {
  list->setFramebuffer(nullptr);
  list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(target, RenderTextureLayout::COPY_SOURCE));
  list->copyTextureRegion(RenderTextureCopyLocation::PlacedFootprint(readback, kFormat, kSize, kSize, 1, kPitch, kOffset),
                          RenderTextureCopyLocation::Subresource(target));
  return c.submit(list);
}

const uint8_t* Pixel(const void* data, unsigned x, unsigned y) {
  return static_cast<const uint8_t*>(data) + kOffset + (y * kPitch + x) * 4;
}

struct ClearFoldDraw {
  std::unique_ptr<RenderTexture> texture;
  std::unique_ptr<RenderDescriptorSet> textures, samplers;
  std::unique_ptr<RenderSampler> sampler;
  std::unique_ptr<RenderPipelineLayout> layout;
  std::unique_ptr<RenderShader> vs, ps;
  std::unique_ptr<RenderPipeline> pipeline, pipeline_after;
  std::unique_ptr<RenderBuffer> vertices;
  RenderInputSlot slot{0, 20};

  bool Init(Context& c, RenderSampleCounts samples) {
    texture = c.device->createTexture(RenderTextureDesc::Texture2D(1, 1, 1, kFormat));
    const RenderDescriptorRange ranges[] = {{RenderDescriptorRangeType::TEXTURE, 0, 1},
                                            {RenderDescriptorRangeType::SAMPLER, 0, 1}};
    const RenderDescriptorSetDesc sets[] = {{&ranges[0], 1}, {&ranges[1], 1}};
    const RenderPushConstantRange push(0, 0, 0, 48, RenderShaderStageFlag::VERTEX | RenderShaderStageFlag::PIXEL);
    const RenderPipelineLayoutDesc desc(&push, 1, sets, 2, false, true);
    textures = c.device->createDescriptorSet(sets[0]);
    samplers = c.device->createDescriptorSet(sets[1]);
    sampler = c.device->createSampler(RenderSamplerDesc{});
    layout = c.device->createPipelineLayout(desc);
    vs = c.shader(g_overlay_vs_spirv, sizeof(g_overlay_vs_spirv));
    ps = c.shader(g_overlay_ps_spirv, sizeof(g_overlay_ps_spirv));
    pipeline = layout && vs && ps ? Graphics(c, layout.get(), vs.get(), ps.get(), true, samples) : nullptr;
    pipeline_after = layout && vs && ps ? Graphics(c, layout.get(), vs.get(), ps.get(), true, samples) : nullptr;
    if (!texture || !textures || !samplers || !sampler || !layout || !pipeline || !pipeline_after) return false;
    textures->setTexture(0, texture.get(), RenderTextureLayout::SHADER_READ);
    samplers->setSampler(0, sampler.get());
    struct Vertex { float x, y, u, v; uint32_t color; };
    const Vertex data[] = {{0,0,0,0,0xff0000ff}, {64,0,0,0,0xff0000ff}, {0,64,0,0,0xff0000ff},
                           {64,0,0,0,0xff0000ff}, {64,64,0,0,0xff0000ff}, {0,64,0,0,0xff0000ff}};
    vertices = c.device->createBuffer(RenderBufferDesc::VertexBuffer(sizeof(data), RenderHeapType::UPLOAD));
    if (!vertices) return false;
    if (void* mapped = vertices->map()) { std::memcpy(mapped, data, sizeof(data)); vertices->unmap(); }
    else return false;
    return true;
  }

  void Draw(RenderCommandList* list, const RenderRect& scissor, bool after_clear = false,
            const RenderPipeline* pipeline_override = nullptr) const {
    struct OverlayPush { float scale[2], translate[2]; uint32_t texture, sampler; float white, peak, knee; uint32_t flags; };
    const OverlayPush push{{2.0f / kSize, -2.0f / kSize}, {-1, 1}, 0xffffffffu, 0, 0, 0, 0, 0};
    list->setViewports(RenderViewport(0, 0, kSize, kSize));
    list->setScissors(scissor);
    list->setGraphicsPipelineLayout(layout.get());
    list->setPipeline(pipeline_override ? pipeline_override : (after_clear ? pipeline_after.get() : pipeline.get()));
    list->setGraphicsDescriptorSet(textures.get(), 0);
    list->setGraphicsDescriptorSet(samplers.get(), 1);
    const RenderVertexBufferView view(vertices->at(0), sizeof(float) * 4 * 6 + sizeof(uint32_t) * 6);
    list->setVertexBuffers(0, &view, 1, &slot);
    list->setGraphicsPushConstants(0, &push);
    list->drawInstanced(6, 1, 0, 0);
  }
};

std::vector<uint8_t> ClearFoldImage(Context& c, bool full_attachment_clear, bool draw_before_clear,
                                    RenderSampleCounts samples, ClearFoldDraw& draw) {
  auto target = c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat, RenderMultisampling(samples)));
  auto resolved = samples == RenderSampleCount::COUNT_1 ? nullptr :
      c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  if (!target || !readback || (samples != RenderSampleCount::COUNT_1 && !resolved)) return {};
  const RenderTexture* attachments[] = {target.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1));
  if (!fb) return {};

  auto init = c.queue->createCommandList();
  if (!init) return {};
  init->begin();
  init->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(target.get(), RenderTextureLayout::COLOR_WRITE));
  init->setFramebuffer(fb.get());
  init->clearColor(0, RenderColor(0, 0, 0, 1));
  init->setFramebuffer(nullptr);
  if (!c.submit(init.get())) return {};

  auto list = c.queue->createCommandList();
  if (!list) return {};
  list->begin();
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(draw.texture.get(), RenderTextureLayout::SHADER_READ));
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(target.get(), RenderTextureLayout::COLOR_WRITE));
  list->setFramebuffer(fb.get());
  const RenderColor clear(0.1f, 0.25f, 0.7f, 1.0f);
  const RenderRect full(0, 0, kSize, kSize);
  const RenderRect left(0, 0, 28, kSize), right(36, 0, kSize, kSize);
  const auto clear_target = [&] {
    if (full_attachment_clear) {
      list->clearColor(0, clear);
    } else {
      list->clearColor(0, clear, &full, 1);
    }
  };
  if (draw_before_clear) {
    draw.Draw(list.get(), left);
    clear_target();
    draw.Draw(list.get(), right, true);
  } else {
    clear_target();
    draw.Draw(list.get(), left, true);
  }
  if (resolved) {
    list->setFramebuffer(nullptr);
    list->resolveTexture(resolved.get(), target.get());
  }
  if (!ReadTarget(c, list.get(), resolved ? resolved.get() : target.get(), readback.get())) return {};
  const auto* data = static_cast<const uint8_t*>(readback->map());
  if (!data) return {};
  std::vector<uint8_t> result;
  for (unsigned y = 0; y < kSize; ++y) {
    const auto* row = Pixel(data, 0, y);
    result.insert(result.end(), row, row + kSize * 4);
  }
  readback->unmap();
  return result;
}

bool PendingClearCopy(Context& c) {
  auto target = c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  if (!target || !readback) return false;
  const RenderTexture* attachments[] = {target.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1));
  if (!fb) return false;

  auto seed = c.queue->createCommandList();
  if (!seed) return false;
  seed->begin();
  seed->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(target.get(), RenderTextureLayout::COLOR_WRITE));
  seed->setFramebuffer(fb.get());
  seed->clearColor(0, RenderColor(0, 0, 0, 1));
  seed->setFramebuffer(nullptr);
  if (!c.submit(seed.get())) return false;

  auto list = c.queue->createCommandList();
  if (!list) return false;
  const RenderColor expected(0.1f, 0.25f, 0.7f, 1.0f);
  list->begin();
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(target.get(), RenderTextureLayout::COLOR_WRITE));
  list->setFramebuffer(fb.get());
  const RenderColor earlier(0.9f, 0.05f, 0.2f, 1.0f);
  const RenderRect full(0, 0, kSize, kSize);
  list->clearColor(0, earlier, &full, 1);
  list->clearColor(0, expected);
  // Intentionally copy immediately: no framebuffer switch or barrier may flush this deferred load clear.
  list->copyTextureRegion(RenderTextureCopyLocation::PlacedFootprint(readback.get(), kFormat, kSize, kSize, 1, kPitch, kOffset),
                          RenderTextureCopyLocation::Subresource(target.get()));
  if (!c.submit(list.get())) return false;
  const auto* data = static_cast<const uint8_t*>(readback->map());
  if (!data) return false;
  const auto* pixel = Pixel(data, kSize / 2, kSize / 2);
  const int r = int(expected.r * 255), g = int(expected.g * 255), b = int(expected.b * 255);
  const bool passed = std::abs(int(pixel[0]) - r) <= 1 && std::abs(int(pixel[1]) - g) <= 1 &&
                      std::abs(int(pixel[2]) - b) <= 1 && pixel[3] == 255;
  const uint8_t values[] = {pixel[0], pixel[1], pixel[2], pixel[3]};
  readback->unmap();
  std::printf("%s pending whole clear is visible to an immediate texture copy: %u,%u,%u,%u\n",
              passed ? "PASS" : "FAIL", values[0], values[1], values[2], values[3]);
  return passed;
}

bool PendingClearFullTextureCopy(Context& c) {
  auto source = c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat));
  auto destination = c.device->createTexture(RenderTextureDesc::Texture2D(kSize, kSize, 1, kFormat));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  if (!source || !destination || !readback) return false;
  const RenderTexture* attachments[] = {source.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1));
  const RenderColor earlier(0.9f, 0.05f, 0.2f, 1.0f);
  const RenderColor expected(0.25f, 0.5f, 0.75f, 1.0f);
  const RenderRect full(0, 0, kSize, kSize);
  auto seed = c.queue->createCommandList();
  if (!fb || !seed) return false;
  seed->begin();
  seed->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(source.get(), RenderTextureLayout::COLOR_WRITE));
  seed->setFramebuffer(fb.get());
  seed->clearColor(0, earlier, &full, 1);
  if (!c.submit(seed.get())) return false;

  auto list = c.queue->createCommandList();
  if (!list) return false;
  list->begin();
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(source.get(), RenderTextureLayout::COLOR_WRITE));
  list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(destination.get(), RenderTextureLayout::COPY_DEST));
  list->setFramebuffer(fb.get());
  list->clearColor(0, expected);
  list->copyTexture(destination.get(), source.get());
  if (!ReadTarget(c, list.get(), destination.get(), readback.get())) return false;
  const auto* data = static_cast<const uint8_t*>(readback->map());
  if (!data) return false;
  const auto* pixel = Pixel(data, kSize / 2, kSize / 2);
  const bool passed = std::abs(int(pixel[0]) - 64) <= 1 && std::abs(int(pixel[1]) - 128) <= 1 &&
                      std::abs(int(pixel[2]) - 191) <= 1 && pixel[3] == 255;
  std::printf("%s pending whole clear is visible to full texture copy: %u,%u,%u,%u\n",
              passed ? "PASS" : "FAIL", pixel[0], pixel[1], pixel[2], pixel[3]);
  readback->unmap();
  return passed;
}

bool PendingClearDispatch(Context& c) {
  auto source = c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat));
  auto output = c.device->createBuffer(RenderBufferDesc::UploadBuffer(
      12, RenderBufferFlag::STORAGE | RenderBufferFlag::UNORDERED_ACCESS));
  auto seed_readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  if (!source || !output || !seed_readback) return false;
  const uint32_t initial_output[] = {17, 19, 23};
  if (void* mapped = output->map()) { std::memcpy(mapped, initial_output, sizeof(initial_output)); output->unmap(); }
  else return false;
  const RenderTexture* attachments[] = {source.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1));
  const RenderColor earlier(0.9f, 0.05f, 0.2f, 1.0f);
  const RenderRect full(0, 0, kSize, kSize);
  auto seed = c.queue->createCommandList();
  if (!fb || !seed) return false;
  seed->begin();
  seed->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(source.get(), RenderTextureLayout::COLOR_WRITE));
  seed->setFramebuffer(fb.get());
  seed->clearColor(0, earlier, &full, 1);
  if (!ReadTarget(c, seed.get(), source.get(), seed_readback.get())) return false;
  const auto* seeded = static_cast<const uint8_t*>(seed_readback->map());
  if (!seeded) return false;
  const auto* seed_pixel = Pixel(seeded, kSize / 2, kSize / 2);
  const bool seed_passed = std::abs(int(seed_pixel[0]) - 229) <= 1 &&
                           std::abs(int(seed_pixel[1]) - 13) <= 1 &&
                           std::abs(int(seed_pixel[2]) - 51) <= 1 && seed_pixel[3] == 255;
  seed_readback->unmap();
  if (!seed_passed) return false;
  const RenderDescriptorRange ranges[] = {
      {RenderDescriptorRangeType::TEXTURE, 0, 1},
      {RenderDescriptorRangeType::READ_WRITE_BYTE_ADDRESS_BUFFER, 1, 1}};
  const RenderDescriptorSetDesc set_desc(ranges, 2);
  auto set = c.device->createDescriptorSet(set_desc);
  auto layout = c.device->createPipelineLayout(RenderPipelineLayoutDesc(nullptr, 0, &set_desc, 1));
  const char source_msl[] = R"(
#include <metal_stdlib>
using namespace metal;
struct Args { texture2d<float, access::read> image [[id(0)]]; device uint *out [[id(1)]]; };
kernel void main0(device const Args& a [[buffer(0)]]) {
  const float4 value = a.image.read(uint2(32, 32));
  a.out[0] = uint(round(value.r * 255.0f));
  a.out[1] = uint(round(value.g * 255.0f));
  a.out[2] = uint(round(value.b * 255.0f));
}
)";
  auto shader = c.device->createShader(source_msl, sizeof(source_msl) - 1, "main0", RenderShaderFormat::METAL);
  if (!fb || !set || !layout || !shader || !static_cast<MetalShader*>(shader.get())->library) return false;
  set->setTexture(0, source.get(), RenderTextureLayout::SHADER_READ);
  set->setBuffer(1, output.get());
  auto pipeline = c.device->createComputePipeline(RenderComputePipelineDesc(layout.get(), shader.get(), 1, 1, 1));
  auto* metal_pipeline = static_cast<MetalComputePipeline*>(pipeline.get());
  auto list = c.queue->createCommandList();
  if (!metal_pipeline || !metal_pipeline->state.pipelineState || !list) return false;
  const RenderColor expected(0.25f, 0.5f, 0.75f, 1.0f);
  list->begin();
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(source.get(), RenderTextureLayout::COLOR_WRITE));
  list->barriers(RenderBarrierStage::COMPUTE, RenderBufferBarrier(output.get(), RenderBufferAccess::WRITE));
  list->setComputePipelineLayout(layout.get());
  list->setPipeline(pipeline.get());
  list->setComputeDescriptorSet(set.get(), 0);
  list->setFramebuffer(fb.get());
  list->clearColor(0, expected);
  const bool clear_was_pending = static_cast<MetalCommandList*>(list.get())->pendingClears.active;
  std::printf("%s dispatch starts with a pending clear\n", clear_was_pending ? "PASS" : "FAIL");
  list->dispatch(1, 1, 1);
  const bool clear_consumed = !static_cast<MetalCommandList*>(list.get())->pendingClears.active;
  std::printf("%s dispatch consumes the pending clear before compute\n",
              clear_consumed ? "PASS" : "FAIL");
  if (!c.submit(list.get())) return false;
  const auto* value = static_cast<const uint32_t*>(output->map());
  if (!value) return false;
  const bool readback_passed = value[0] == 64 && value[1] == 128 && value[2] == 191;
  std::printf("%s dispatch reads the pending clear value: expected=64,128,191 got=%u,%u,%u\n",
              readback_passed ? "PASS" : "FAIL", value[0], value[1], value[2]);
  output->unmap();
  return clear_was_pending && clear_consumed && readback_passed;
}

bool PendingClearResolveRegion(Context& c) {
  auto source_desc = RenderTextureDesc::ColorTarget(kSize, kSize, kFormat);
  source_desc.multisampling.sampleCount = RenderSampleCount::COUNT_4;
  auto source = c.device->createTexture(source_desc);
  auto destination = c.device->createTexture(RenderTextureDesc::Texture2D(
      kSize, kSize, 1, kFormat, RenderTextureFlag::STORAGE | RenderTextureFlag::UNORDERED_ACCESS));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  if (!source || !destination || !readback) return false;
  const RenderTexture* attachments[] = {source.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1));
  auto list = c.queue->createCommandList();
  if (!fb || !list) return false;
  const RenderColor expected(0.25f, 0.5f, 0.75f, 1.0f);
  const RenderRect region(0, 0, 32, 32);
  const RenderRect full(0, 0, kSize, kSize);
  const RenderColor earlier(0.9f, 0.05f, 0.2f, 1.0f);
  list->begin();
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(source.get(), RenderTextureLayout::COLOR_WRITE));
  // Plume's partial-resolve encoder uses the COPY fence stage, so the later COPY_SOURCE transition must
  // wait for that stage. This barrier is before the clear and therefore does not flush the pending clear.
  list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(destination.get(), RenderTextureLayout::GENERAL));
  list->setFramebuffer(fb.get());
  // Seed the multisample source through a real draw-based clear. If resolveTextureRegion does not
  // flush the following load-action clear, it will resolve this earlier color instead.
  list->clearColor(0, earlier, &full, 1);
  list->clearColor(0, expected);
  list->resolveTextureRegion(destination.get(), 16, 16, source.get(), &region, RenderResolveMode::AVERAGE);
  list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(destination.get(), RenderTextureLayout::COPY_SOURCE));
  list->copyTextureRegion(RenderTextureCopyLocation::PlacedFootprint(readback.get(), kFormat, kSize, kSize, 1, kPitch, kOffset),
                          RenderTextureCopyLocation::Subresource(destination.get()));
  if (!c.submit(list.get())) return false;
  const auto* data = static_cast<const uint8_t*>(readback->map());
  if (!data) return false;
  const auto* pixel = Pixel(data, 20, 20);
  const bool passed = std::abs(int(pixel[0]) - 64) <= 1 && std::abs(int(pixel[1]) - 128) <= 1 &&
                      std::abs(int(pixel[2]) - 191) <= 1 && pixel[3] == 255;
  std::printf("%s pending clear is visible to partial resolveTextureRegion: %u,%u,%u,%u\n",
              passed ? "PASS" : "FAIL", pixel[0], pixel[1], pixel[2], pixel[3]);
  readback->unmap();
  return passed;
}

std::unique_ptr<RenderPipeline> StencilGraphics(Context& c, const ClearFoldDraw& draw, uint32_t stencil_reference) {
  const RenderInputSlot slot(0, 20);
  const RenderInputElement elements[] = {
      {"POSITION", 0, 0, RenderFormat::R32G32_FLOAT, 0, 0},
      {"TEXCOORD", 0, 1, RenderFormat::R32G32_FLOAT, 0, 8},
      {"COLOR", 0, 2, RenderFormat::R8G8B8A8_UNORM, 0, 16}};
  RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = draw.layout.get();
  desc.vertexShader = draw.vs.get();
  desc.pixelShader = draw.ps.get();
  desc.depthTargetFormat = RenderFormat::D32_FLOAT_S8_UINT;
  desc.stencilEnabled = true;
  desc.stencilReadMask = 0xff;
  desc.stencilWriteMask = 0;
  desc.stencilReference = stencil_reference;
  desc.stencilFrontFace.compareFunction = RenderComparisonFunction::EQUAL;
  desc.stencilBackFace.compareFunction = RenderComparisonFunction::EQUAL;
  desc.renderTargetFormat[0] = kFormat;
  desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
  desc.renderTargetCount = 1;
  desc.inputSlots = &slot;
  desc.inputSlotsCount = 1;
  desc.inputElements = elements;
  desc.inputElementsCount = 3;
  auto result = c.device->createGraphicsPipeline(desc);
  const auto* metal = dynamic_cast<MetalGraphicsPipeline*>(result.get());
  return metal && metal->state.renderPipelineState ? std::move(result) : nullptr;
}

bool PendingDepthStencilFlush(Context& c) {
  constexpr uint32_t stencil = 0x5a;
  auto color = c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat));
  auto depth = c.device->createTexture(RenderTextureDesc::DepthTarget(kSize, kSize, RenderFormat::D32_FLOAT_S8_UINT));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  ClearFoldDraw draw;
  if (!color || !depth || !readback || !draw.Init(c, RenderSampleCount::COUNT_1)) return false;
  const RenderTexture* attachments[] = {color.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1, depth.get()));
  auto pipeline = fb ? StencilGraphics(c, draw, stencil) : nullptr;
  auto list = c.queue->createCommandList();
  if (!fb || !pipeline || !list) return false;

  list->begin();
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(color.get(), RenderTextureLayout::COLOR_WRITE));
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(depth.get(), RenderTextureLayout::DEPTH_WRITE));
  list->setFramebuffer(fb.get());
  list->clearColor(0, RenderColor(0, 0, 0, 1));
  list->clearDepthStencil(false, true, 1.0f, stencil);
  // Rebinding makes Plume encode the deferred depth/stencil clear before the stencil-tested draw.
  list->setFramebuffer(fb.get());
  draw.Draw(list.get(), RenderRect(0, 0, kSize, kSize), false, pipeline.get());
  if (!ReadTarget(c, list.get(), color.get(), readback.get())) return false;
  const auto* pixels = static_cast<const uint8_t*>(readback->map());
  if (!pixels) return false;
  const auto* pixel = Pixel(pixels, kSize / 2, kSize / 2);
  const bool passed = pixel[0] > 250 && pixel[1] < 2 && pixel[2] < 2 && pixel[3] > 250;
  std::printf("%s pending depth/stencil flush preserves stencil value 0x%02x: pixel %u,%u,%u,%u\n",
              passed ? "PASS" : "FAIL", stencil, pixel[0], pixel[1], pixel[2], pixel[3]);
  readback->unmap();
  return passed;
}

bool NonzeroStencilRectangleClear(Context& c) {
  constexpr uint32_t stencil = 0x5a;
  auto color = c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat));
  auto depth = c.device->createTexture(RenderTextureDesc::DepthTarget(kSize, kSize, RenderFormat::D32_FLOAT_S8_UINT));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  ClearFoldDraw draw;
  if (!color || !depth || !readback || !draw.Init(c, RenderSampleCount::COUNT_1)) return false;
  const RenderTexture* attachments[] = {color.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1, depth.get()));
  auto pipeline = fb ? StencilGraphics(c, draw, stencil) : nullptr;
  auto list = c.queue->createCommandList();
  if (!fb || !pipeline || !list) return false;

  const RenderRect full(0, 0, kSize, kSize);
  list->begin();
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(color.get(), RenderTextureLayout::COLOR_WRITE));
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(depth.get(), RenderTextureLayout::DEPTH_WRITE));
  list->setFramebuffer(fb.get());
  list->clearColor(0, RenderColor(0, 0, 0, 1));
  list->clearDepthStencil(false, true, 1.0f, stencil, &full, 1);
  draw.Draw(list.get(), full, false, pipeline.get());
  if (!ReadTarget(c, list.get(), color.get(), readback.get())) return false;
  const auto* pixels = static_cast<const uint8_t*>(readback->map());
  if (!pixels) return false;
  const auto* pixel = Pixel(pixels, kSize / 2, kSize / 2);
  const bool passed = pixel[0] > 250 && pixel[1] < 2 && pixel[2] < 2 && pixel[3] > 250;
  std::printf("%s nonzero stencil rectangle clear: pixel %u,%u,%u,%u\n",
              passed ? "PASS" : "FAIL", pixel[0], pixel[1], pixel[2], pixel[3]);
  readback->unmap();
  return passed;
}

bool PendingClearTests(Context& c) {
  for (const auto samples : {RenderSampleCount::COUNT_1, RenderSampleCount::COUNT_2, RenderSampleCount::COUNT_4}) {
    ClearFoldDraw draw;
    if (!draw.Init(c, samples)) return false;
    for (const bool draw_before_clear : {false, true}) {
      const auto quad = ClearFoldImage(c, false, draw_before_clear, samples, draw);
      const auto folded = ClearFoldImage(c, true, draw_before_clear, samples, draw);
      if (quad.size() != kSize * kSize * 4 || quad != folded) {
        std::fprintf(stderr, "clear fold mismatch samples=%u draw_before_clear=%d\n", unsigned(samples), draw_before_clear);
        if (quad.size() == folded.size()) {
          size_t differing_pixels = 0;
          for (size_t i = 0; i < quad.size(); i += 4) {
            if (!std::equal(quad.begin() + i, quad.begin() + i + 4, folded.begin() + i)) {
              if (!differing_pixels++) {
                std::fprintf(stderr, "first pixel differs at (%zu,%zu): quad=%u,%u,%u,%u folded=%u,%u,%u,%u\n",
                             (i / 4) % kSize, (i / 4) / kSize, quad[i], quad[i + 1], quad[i + 2], quad[i + 3],
                             folded[i], folded[i + 1], folded[i + 2], folded[i + 3]);
              }
            }
          }
          std::fprintf(stderr, "differing pixels=%zu\n", differing_pixels);
        }
        return false;
      }
      std::printf("PASS Plume pending full-clear fold samples=%u draw_before_clear=%d matches rectangle clear\n",
                  unsigned(samples), draw_before_clear);
    }
  }
  bool passed = true;
  passed &= PendingClearCopy(c);
  passed &= PendingClearFullTextureCopy(c);
  passed &= PendingClearDispatch(c);
  passed &= PendingClearResolveRegion(c);
  passed &= PendingDepthStencilFlush(c);
  passed &= NonzeroStencilRectangleClear(c);
  return passed;
}
bool Near(const uint8_t* pixel, int r, int g, int b, int a = 255) {
  const int wanted[] = {r, g, b, a};
  for (int i = 0; i < 4; ++i) if (std::abs(int(pixel[i]) - wanted[i]) > 1) return false;
  return true;
}

bool Draw(Context& c, bool orientation, bool bad_flip, bool bad_push) {
  auto target = c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat));
  auto input = c.device->createTexture(RenderTextureDesc::Texture2D(kSize, kSize, 1, kFormat));
  auto upload = c.device->createBuffer(RenderBufferDesc::UploadBuffer(kSize * kSize * 4));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  if (!target || !input || !upload || !readback) return false;
  auto* pixels = static_cast<uint8_t*>(upload->map());
  if (!pixels) return false;
  for (unsigned y = 0; y < kSize; ++y) for (unsigned x = 0; x < kSize; ++x) {
    auto* p = pixels + (y * kSize + x) * 4;
    p[0] = y < 32 ? 64 : 192; p[1] = x < 32 ? 64 : 192; p[2] = 0; p[3] = 255;
  }
  upload->unmap();
  auto* cleared = readback->map();
  if (!cleared) return false;
  std::memset(cleared, 0xCD, kOffset + kPitch * kSize * 4); readback->unmap();
  const RenderTexture* attachments[] = {target.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1));
  const RenderDescriptorRange ranges[] = {{RenderDescriptorRangeType::TEXTURE, 0, 1}, {RenderDescriptorRangeType::SAMPLER, 0, 1}};
  const RenderDescriptorSetDesc sets[] = {{&ranges[0], 1}, {&ranges[1], 1}};
  auto textures = c.device->createDescriptorSet(sets[0]);
  auto samplers = c.device->createDescriptorSet(sets[1]);
  auto sampler = c.device->createSampler(RenderSamplerDesc{});
  if (!fb || !textures || !samplers || !sampler) return false;
  textures->setTexture(0, input.get(), RenderTextureLayout::SHADER_READ);
  samplers->setSampler(0, sampler.get());
  struct OverlayPush { float scale[2], translate[2]; uint32_t texture, sampler; float white, peak, knee; uint32_t flags; };
  const RenderPushConstantRange push_range(0, 0, 0, orientation ? sizeof(OverlayPush) : 16,
                                            RenderShaderStageFlag::VERTEX | RenderShaderStageFlag::PIXEL);
  const RenderPipelineLayoutDesc layout_desc(&push_range, 1, sets, orientation ? 2 : 1, false, orientation);
  auto layout = c.device->createPipelineLayout(layout_desc);
  auto vs = orientation ? c.shader(g_overlay_vs_spirv, sizeof(g_overlay_vs_spirv), !bad_flip)
                        : c.shader(g_fullscreen_vs_spirv, sizeof(g_fullscreen_vs_spirv));
  auto ps = orientation ? c.shader(g_overlay_ps_spirv, sizeof(g_overlay_ps_spirv))
                        : c.shader(g_metal_shader_sample_fixture_spirv, sizeof(g_metal_shader_sample_fixture_spirv));
  if (!layout || !vs || !ps) return false;
  auto pipeline = Graphics(c, layout.get(), vs.get(), ps.get(), orientation);
  if (!pipeline) return false;
  struct Vertex { float x, y, u, v; uint32_t color; };
  const Vertex vertices[] = {{8,8,0,0,0xff0000ff}, {24,8,0,0,0xff0000ff}, {8,24,0,0,0xff0000ff},
                             {24,8,0,0,0xff0000ff}, {24,24,0,0,0xff0000ff}, {8,24,0,0,0xff0000ff}};
  auto vb = c.device->createBuffer(RenderBufferDesc::VertexBuffer(sizeof(vertices), RenderHeapType::UPLOAD));
  if (!vb) return false;
  void* mapped = vb->map();
  if (!mapped) return false;
  std::memcpy(mapped, vertices, sizeof(vertices)); vb->unmap();
  auto list = c.queue->createCommandList();
  if (!list) return false;
  list->begin();
  list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(input.get(), RenderTextureLayout::COPY_DEST));
  list->copyTextureRegion(RenderTextureCopyLocation::Subresource(input.get()),
                          RenderTextureCopyLocation::PlacedFootprint(upload.get(), kFormat, kSize, kSize, 1, kSize));
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(input.get(), RenderTextureLayout::SHADER_READ));
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(target.get(), RenderTextureLayout::COLOR_WRITE));
  list->setFramebuffer(fb.get()); list->clearColor();
  list->setViewports(RenderViewport(0, 0, kSize, kSize)); list->setScissors(RenderRect(0, 0, kSize, kSize));
  list->setGraphicsPipelineLayout(layout.get()); list->setPipeline(pipeline.get());
  list->setGraphicsDescriptorSet(textures.get(), 0);
  if (orientation) {
    list->setGraphicsDescriptorSet(samplers.get(), 1);
    const RenderInputSlot slot(0, sizeof(Vertex)); const RenderVertexBufferView view(vb->at(0), sizeof(vertices));
    list->setVertexBuffers(0, &view, 1, &slot);
    const OverlayPush push{{2.0f / kSize, -2.0f / kSize}, {-1, 1}, 0xffffffffu, 0, 0, 0, 0, 0};
    list->setGraphicsPushConstants(0, &push); list->drawInstanced(6, 1, 0, 0);
  } else {
    const float push[4] = {0, 0, bad_push ? 0.5f : 0.25f, 0};
    list->setGraphicsPushConstants(0, push); list->drawInstanced(3, 1, 0, 0);
  }
  if (!ReadTarget(c, list.get(), target.get(), readback.get())) return false;
  const auto* data = readback->map();
  if (!data) return false;
  bool ok = orientation ? Near(Pixel(data, 16, 16), 255, 0, 0) && Near(Pixel(data, 16, 48), 0, 0, 0)
                        : Near(Pixel(data, 8, 8), 64, 64, 64) && Near(Pixel(data, 48, 8), 64, 192, 64) &&
                          Near(Pixel(data, 8, 48), 192, 64, 64) && Near(Pixel(data, 48, 48), 192, 192, 64);
  ok = ok && static_cast<const uint8_t*>(data)[0] == 0xCD && static_cast<const uint8_t*>(data)[kOffset + kSize * 4] == 0xCD;
  if (!ok) {
    const auto* top = Pixel(data, orientation ? 16 : 8, orientation ? 16 : 8);
    const auto* bottom = Pixel(data, orientation ? 16 : 8, 48);
    std::fprintf(stderr, "readback top=%u,%u,%u,%u bottom=%u,%u,%u,%u\n",
                 top[0], top[1], top[2], top[3], bottom[0], bottom[1], bottom[2], bottom[3]);
  }
  readback->unmap();
  return ok;
}

bool Compute(Context& c) {
  auto output = c.device->createBuffer(RenderBufferDesc::DefaultBuffer(32, RenderBufferFlag::STORAGE | RenderBufferFlag::UNORDERED_ACCESS));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(32));
  const RenderDescriptorRange range(RenderDescriptorRangeType::READ_WRITE_BYTE_ADDRESS_BUFFER, 0, 1);
  const RenderDescriptorSetDesc set_desc(&range, 1);
  auto set = c.device->createDescriptorSet(set_desc);
  const RenderPushConstantRange push(0, 0, 0, 4, RenderShaderStageFlag::COMPUTE);
  auto layout = c.device->createPipelineLayout(RenderPipelineLayoutDesc(&push, 1, &set_desc, 1));
  auto shader = c.shader(g_metal_shader_compute_fixture_spirv, sizeof(g_metal_shader_compute_fixture_spirv));
  if (!output || !readback || !set || !layout || !shader) return false;
  set->setBuffer(0, output.get());
  auto pipeline = c.device->createComputePipeline(RenderComputePipelineDesc(layout.get(), shader.get(), 8, 1, 1));
  auto* metal = static_cast<MetalComputePipeline*>(pipeline.get());
  if (!metal || !metal->state.pipelineState) return false;
  auto list = c.queue->createCommandList();
  if (!list) return false;
  list->begin();
  list->barriers(RenderBarrierStage::COMPUTE, RenderBufferBarrier(output.get(), RenderBufferAccess::WRITE));
  list->setComputePipelineLayout(layout.get()); list->setPipeline(pipeline.get());
  list->setComputeDescriptorSet(set.get(), 0); const uint32_t base = 42; list->setComputePushConstants(0, &base);
  list->dispatch(1, 1, 1);
  list->barriers(RenderBarrierStage::COPY, RenderBufferBarrier(output.get(), RenderBufferAccess::READ));
  list->copyBufferRegion(readback->at(0), output->at(0), 32);
  if (!c.submit(list.get())) return false;
  auto* words = static_cast<const uint32_t*>(readback->map());
  if (!words) return false;
  bool ok = true; for (unsigned i = 0; i < 8; ++i) {
    if (words[i] != 42 + i * 3) { std::fprintf(stderr, "compute[%u]=%u expected %u\n", i, words[i], 42 + i * 3); ok = false; }
  }
  readback->unmap(); return ok;
}

bool UploadToCompute(Context& c, bool graphics_only) {
  namespace Stage = RenderBarrierStage;
  const auto stages = mcla::gpu::TextureUploadReadStages(mcla::gpu::Backend::kMetal);
  if (mcla::gpu::TextureUploadReadStages(mcla::gpu::Backend::kVulkan) != Stage::GRAPHICS ||
      !(mcla::gpu::TextureUploadReadStages(mcla::gpu::Backend::kD3D12) & Stage::COMPUTE)) return false;
  auto image = c.device->createTexture(RenderTextureDesc::Texture2D(1, 1, 1, kFormat));
  auto upload = c.device->createBuffer(RenderBufferDesc::UploadBuffer(256));
  auto output = c.device->createBuffer(RenderBufferDesc::DefaultBuffer(4, RenderBufferFlag::STORAGE | RenderBufferFlag::UNORDERED_ACCESS));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(4));
  if (!image || !upload || !output || !readback) return false;
  auto* bytes = static_cast<uint8_t*>(upload->map());
  if (!bytes) return false;
  std::memset(bytes, 0, 256); bytes[0] = 173; bytes[3] = 255; upload->unmap();
  const RenderDescriptorRange ranges[] = {{RenderDescriptorRangeType::TEXTURE, 0, 1},
      {RenderDescriptorRangeType::READ_WRITE_BYTE_ADDRESS_BUFFER, 1, 1}};
  const RenderDescriptorSetDesc desc(ranges, 2);
  auto set = c.device->createDescriptorSet(desc);
  auto layout = c.device->createPipelineLayout(RenderPipelineLayoutDesc(nullptr, 0, &desc, 1));
  const char source[] = R"(
#include <metal_stdlib>
using namespace metal;
struct Args { texture2d<float, access::read> image [[id(0)]]; device uint *out [[id(1)]]; };
kernel void main0(device const Args& a [[buffer(0)]]) { a.out[0] = uint(round(a.image.read(uint2(0)).r * 255.0f)); }
)";
  auto shader = c.device->createShader(source, sizeof(source) - 1, "main0", RenderShaderFormat::METAL);
  if (!set || !layout || !shader || !static_cast<MetalShader*>(shader.get())->library) return false;
  set->setTexture(0, image.get(), RenderTextureLayout::SHADER_READ); set->setBuffer(1, output.get());
  auto pipeline = c.device->createComputePipeline(RenderComputePipelineDesc(layout.get(), shader.get(), 1, 1, 1));
  auto list = c.queue->createCommandList();
  if (!pipeline || !static_cast<MetalComputePipeline*>(pipeline.get())->state.pipelineState || !list) return false;
  list->begin();
  list->barriers(Stage::COPY, RenderTextureBarrier(image.get(), RenderTextureLayout::COPY_DEST));
  list->copyTextureRegion(RenderTextureCopyLocation::Subresource(image.get()), RenderTextureCopyLocation::PlacedFootprint(upload.get(), kFormat, 1, 1, 1, 64));
  list->barriers(graphics_only ? Stage::GRAPHICS : stages, RenderTextureBarrier(image.get(), RenderTextureLayout::SHADER_READ));
  const auto* metal = static_cast<MetalCommandList*>(list.get());
  const bool ordered = metal->fenceSlots.wait[MetalBarrierStage::COMPUTE][MetalBarrierStage::COPY] >= 0;
  list->barriers(Stage::COMPUTE, RenderBufferBarrier(output.get(), RenderBufferAccess::WRITE));
  list->setComputePipelineLayout(layout.get()); list->setPipeline(pipeline.get()); list->setComputeDescriptorSet(set.get(), 0);
  list->dispatch(1, 1, 1);
  list->barriers(Stage::COPY, RenderBufferBarrier(output.get(), RenderBufferAccess::READ));
  list->copyBufferRegion(readback->at(0), output->at(0), 4);
  if (!c.submit(list.get())) return false;
  auto* value = static_cast<const uint32_t*>(readback->map());
  if (!value) return false;
  const uint32_t observed = *value; readback->unmap();
  std::printf("upload compute read=%u copy-to-compute fence=%s\n", observed, ordered ? "yes" : "no");
  return ordered && observed == 173;
}

bool SampleArrays(Context& c, bool sparse, int fault, bool high_slot = false) {
  auto target = c.device->createTexture(RenderTextureDesc::ColorTarget(kSize, kSize, kFormat));
  auto image0 = c.device->createTexture(RenderTextureDesc::Texture2D(2, 1, 1, kFormat));
  auto image1 = c.device->createTexture(RenderTextureDesc::Texture2D(2, 1, 1, kFormat));
  auto upload = c.device->createBuffer(RenderBufferDesc::UploadBuffer(512));
  auto readback = c.device->createBuffer(RenderBufferDesc::ReadbackBuffer(kOffset + kPitch * kSize * 4));
  if (!target || !image0 || !image1 || !upload || !readback) return false;
  auto* bytes = static_cast<uint8_t*>(upload->map());
  if (!bytes) return false;
  std::memset(bytes, 0, 512);
  const uint8_t blue[] = {0,0,255,255, 0,0,255,255};
  const uint8_t red_green[] = {255,0,0,255, 0,255,0,255};
  std::memcpy(bytes, blue, sizeof(blue)); std::memcpy(bytes + 256, red_green, sizeof(red_green)); upload->unmap();
  RenderSamplerDesc sampler_desc; sampler_desc.minFilter = sampler_desc.magFilter = RenderFilter::NEAREST;
  sampler_desc.mipmapMode = RenderMipmapMode::NEAREST; sampler_desc.addressU = RenderTextureAddressMode::CLAMP;
  auto clamp = c.device->createSampler(sampler_desc);
  sampler_desc.addressU = RenderTextureAddressMode::WRAP;
  auto wrap = c.device->createSampler(sampler_desc);
  const RenderDescriptorRange texture_range(RenderDescriptorRangeType::TEXTURE, 0, 2);
  const RenderDescriptorRange sampler_range(RenderDescriptorRangeType::SAMPLER, 0, 2);
  const RenderDescriptorRange sparse_ranges[] = {{RenderDescriptorRangeType::SAMPLER, 0, 1}, {RenderDescriptorRangeType::TEXTURE, 2, 1}};
  RenderDescriptorSetDesc descs[5]{};
  if (sparse) { descs[3] = {sparse_ranges, 2}; descs[4] = descs[3]; }
  else { descs[0] = {&texture_range, 1, true, high_slot ? 32768u : 2u}; descs[1] = {&sampler_range, 1, true, 2}; }
  auto set0 = c.device->createDescriptorSet(descs[sparse ? 3 : 0]);
  auto set1 = c.device->createDescriptorSet(descs[sparse ? 4 : 1]);
  if (!clamp || !wrap || !set0 || !set1) return false;
  if (sparse) {
    set0->setSampler(0, clamp.get()); set0->setTexture(1, image1.get(), RenderTextureLayout::SHADER_READ);
    set1->setSampler(0, clamp.get()); set1->setTexture(1, image0.get(), RenderTextureLayout::SHADER_READ);
    // Give the otherwise unused padding a valid decoy, so a faulty layout reads a safe wrong value.
    auto* raw_set = static_cast<MetalDescriptorSet*>(set0.get());
    auto* raw_tex = static_cast<MetalTexture*>(image0.get());
    auto* ids = reinterpret_cast<MTL::ResourceID*>(static_cast<uint8_t*>(raw_set->argumentBuffer.mtl->contents()) + raw_set->argumentBuffer.offset);
    ids[1] = raw_tex->mtl->gpuResourceID();
  } else {
    set0->setTexture(0, image0.get(), RenderTextureLayout::SHADER_READ); set0->setTexture(high_slot ? 20000 : 1, image1.get(), RenderTextureLayout::SHADER_READ);
    if (high_slot) set0->setTexture(32768, image0.get(), RenderTextureLayout::SHADER_READ);
    set1->setSampler(0, clamp.get()); set1->setSampler(1, wrap.get());
  }
  const RenderPushConstantRange push(0, 0, 0, 8, RenderShaderStageFlag::PIXEL);
  auto layout = c.device->createPipelineLayout(RenderPipelineLayoutDesc(sparse ? nullptr : &push, sparse ? 0 : 1, descs, sparse ? 5 : 2));
  auto vs = c.shader(g_fullscreen_vs_spirv, sizeof(g_fullscreen_vs_spirv));
  auto ps = sparse ? c.shader(g_metal_shader_sparse_fixture_spirv, sizeof(g_metal_shader_sparse_fixture_spirv), true, fault)
                   : c.shader(g_metal_shader_bindless_fixture_spirv, sizeof(g_metal_shader_bindless_fixture_spirv));
  if (!layout || !vs || !ps) return false;
  auto pipeline = Graphics(c, layout.get(), vs.get(), ps.get(), false);
  const RenderTexture* attachments[] = {target.get()};
  auto fb = c.device->createFramebuffer(RenderFramebufferDesc(attachments, 1));
  auto list = c.queue->createCommandList();
  if (!pipeline || !fb || !list) return false;
  list->begin();
  for (auto* tex : {image0.get(), image1.get()}) list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(tex, RenderTextureLayout::COPY_DEST));
  list->copyTextureRegion(RenderTextureCopyLocation::Subresource(image0.get()), RenderTextureCopyLocation::PlacedFootprint(upload.get(), kFormat, 2, 1, 1, 64, 0));
  list->copyTextureRegion(RenderTextureCopyLocation::Subresource(image1.get()), RenderTextureCopyLocation::PlacedFootprint(upload.get(), kFormat, 2, 1, 1, 64, 256));
  for (auto* tex : {image0.get(), image1.get()}) list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(tex, RenderTextureLayout::SHADER_READ));
  list->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(target.get(), RenderTextureLayout::COLOR_WRITE));
  list->setFramebuffer(fb.get()); list->clearColor();
  list->setViewports(RenderViewport(0, 0, kSize, kSize)); list->setScissors(RenderRect(0, 0, kSize, kSize));
  list->setGraphicsPipelineLayout(layout.get()); list->setPipeline(pipeline.get());
  list->setGraphicsDescriptorSet(set0.get(), sparse ? 3 : 0); list->setGraphicsDescriptorSet(set1.get(), sparse ? 4 : 1);
  if (!sparse) { const uint32_t indices[] = {high_slot ? 20000u : 1u, 1}; list->setGraphicsPushConstants(0, indices); }
  list->drawInstanced(3, 1, 0, 0);
  if (!ReadTarget(c, list.get(), target.get(), readback.get())) return false;
  auto* result = readback->map(); if (!result) return false;
  const auto* pixel = Pixel(result, 32, 32);
  const bool ok = sparse ? Near(pixel, 0, 255, 0) : Near(pixel, 255, 0, 0);
  if (!ok) std::fprintf(stderr, "sample %s got %u,%u,%u,%u\n", sparse ? "sparse" : "bindless", pixel[0], pixel[1], pixel[2], pixel[3]);
  readback->unmap(); return ok;
}
}

int main(int argc, char** argv) {
  const std::string arg = argc > 1 ? argv[1] : "";
  if (!arg.empty() && arg != "--bad-flip" && arg != "--bad-push" && arg != "--bad-padding" && arg != "--bad-set" && arg != "--bad-upload-barrier") return 2;
  Context context;
  if (!context.device || !context.queue) return 2;
  auto failure = std::make_shared<std::atomic<int64_t>>(0);
  NoteMetalCommandBufferFailure(failure, 4);
  NoteMetalCommandBufferFailure(failure, 11);
  const bool loss = failure->load() == 4;
  auto unknown = std::make_shared<std::atomic<int64_t>>(0);
  NoteMetalCommandBufferFailure(unknown, 0);
  const bool loss_unknown = unknown->load() == -1;
  std::printf("%s Metal failure records first error and unknown errors\n", loss && loss_unknown ? "PASS" : "FAIL");
  auto native_test = context.device->createTexture(RenderTextureDesc::Texture2D(4, 4, 1, kFormat));
  auto* native = native_test ? dynamic_cast<MetalTexture*>(native_test.get()) : nullptr;
  MetalDrawable drawable;
  const bool native_texture = native && native->mtl && GetMetalTexture(native_test.get()) == native->mtl &&
                              GetMetalTexture(nullptr) == nullptr && GetMetalTexture(&drawable) == nullptr;
  std::printf("%s native texture access\n", native_texture ? "PASS" : "FAIL");
  const bool samples = SupportedSamples(context);
  std::printf("%s requested 8x uses a supported target and pipeline\n", samples ? "PASS" : "FAIL");
  auto* native_device = static_cast<MetalDevice*>(context.device.get());
  const bool clear = PendingClearTests(context);
  std::printf("%s pending clear folding and readbacks\n", clear ? "PASS" : "FAIL");
  const bool orientation = Draw(context, true, arg == "--bad-flip", false);
  std::printf("%s orientation and texture readback\n", orientation ? "PASS" : "FAIL"); std::fflush(stdout);
  const bool binding = Draw(context, false, false, arg == "--bad-push");
  std::printf("%s texture binding, rows and push constants\n", binding ? "PASS" : "FAIL"); std::fflush(stdout);
  const bool compute = Compute(context);
  std::printf("%s compute buffer readback\n", compute ? "PASS" : "FAIL"); std::fflush(stdout);
  const bool upload_compute = UploadToCompute(context, arg == "--bad-upload-barrier");
  std::printf("%s uploaded texture compute ordering\n", upload_compute ? "PASS" : "FAIL");
  const bool bindless = SampleArrays(context, false, 0);
  std::printf("%s boundless texture and sampler slot 1\n", bindless ? "PASS" : "FAIL"); std::fflush(stdout);
  const bool sparse = SampleArrays(context, true, arg == "--bad-padding" ? 1 : arg == "--bad-set" ? 2 : 0);
  std::printf("%s sparse set 3 binding 2\n", sparse ? "PASS" : "FAIL"); std::fflush(stdout);
  const bool high = SampleArrays(context, false, 0, true);
  std::printf("%s boundless texture slot 20000 and bounds\n", high ? "PASS" : "FAIL"); std::fflush(stdout);
  auto never_signaled = context.device->createCommandFence();
  NoteMetalCommandBufferFailure(native_device->commandBufferError, 4);
  if (never_signaled) context.queue->waitForCommandFence(never_signaled.get());
  const bool lost_wait = never_signaled && native_device->commandBufferError->load() == 4;
  std::printf("%s unsignaled fence returns after Metal failure\n", lost_wait ? "PASS" : "FAIL");
  return loss && loss_unknown && native_texture && samples && clear && orientation && binding &&
             compute && upload_compute && bindless && sparse && high && lost_wait
             ? 0
             : 1;
}

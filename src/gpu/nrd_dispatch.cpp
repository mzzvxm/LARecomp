#include "nrd_dispatch.h"

#include <plume_render_interface_builders.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

namespace mcla::gpu {
namespace {

using namespace plume;
constexpr nrd::Identifier kReference = 0;
constexpr uint32_t kConstantBufferAlignment = 256;
constexpr size_t kSpaceCount = 2;

using SetBuilders = std::array<RenderDescriptorSetBuilder, kSpaceCount>;

struct Binding {
  uint32_t space;
  uint32_t slot;
};

struct Pipeline {
  SetBuilders sets;
  std::vector<Binding> textures;
  std::vector<Binding> samplers;
  Binding constants{};
  std::unique_ptr<RenderPipelineLayout> layout;
  std::unique_ptr<RenderPipeline> compute;
};

struct Texture {
  std::unique_ptr<RenderTexture> image;
  std::unique_ptr<RenderTextureView> view;
};

struct Dispatch {
  std::string name;
  std::vector<nrd::ResourceDesc> resources;
  std::vector<uint8_t> constants;
  uint16_t pipeline;
  uint16_t grid_width;
  uint16_t grid_height;
};

const char* ResourceName(nrd::ResourceType type) {
  switch (type) {
    case nrd::ResourceType::IN_SIGNAL: return "IN_SIGNAL";
    case nrd::ResourceType::OUT_SIGNAL: return "OUT_SIGNAL";
    case nrd::ResourceType::PERMANENT_POOL: return "permanent";
    case nrd::ResourceType::TRANSIENT_POOL: return "transient";
    default: return "unknown";
  }
}

std::nullptr_t Fail(std::ostream* log, const char* message) {
  if (log) *log << "NRD: " << message << '\n';
  return nullptr;
}

}  // namespace

struct NrdDispatch::Frame::Pass {
  const Pipeline* pipeline = nullptr;
  std::unique_ptr<RenderBuffer> constants;
  std::array<std::unique_ptr<RenderDescriptorSet>, kSpaceCount> sets;
  std::vector<RenderTextureBarrier> barriers;
};

struct NrdDispatch::State {
  RenderDevice& device;
  RenderShaderFormat format;
  NrdApi api;
  std::shared_ptr<const void> module;
  uint16_t width;
  uint16_t height;
  std::ostream* log;
  InspectShader inspect_shader;
  nrd::Instance* instance = nullptr;
  const nrd::InstanceDesc* desc = nullptr;
  nrd::SPIRVBindingOffsets shifts{};
  std::vector<std::unique_ptr<RenderSampler>> samplers;
  std::vector<Texture> permanent;
  std::vector<Texture> transient;
  std::vector<std::unique_ptr<Pipeline>> pipelines;
  bool needs_restart = true;

  ~State() {
    if (instance) api.destroy_instance(*instance);
  }

  bool AllocatePool(std::vector<Texture>& pool, const nrd::TextureDesc* textures, uint32_t count) {
    pool.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
      const auto& tex = textures[i];
      if (tex.format != nrd::Format::RGBA32_SFLOAT || !tex.downsampleFactor) return false;
      const uint32_t factor = tex.downsampleFactor;
      constexpr auto format = RenderFormat::R32G32B32A32_FLOAT;
      auto& texture = pool.emplace_back();
      texture.image = device.createTexture(RenderTextureDesc::Texture2D(
          (width + factor - 1) / factor, (height + factor - 1) / factor, 1, format,
          RenderTextureFlag::STORAGE | RenderTextureFlag::UNORDERED_ACCESS));
      if (!texture.image) return false;
      texture.view = texture.image->createTextureView(RenderTextureViewDesc::Texture2D(format));
      if (!texture.view) return false;
    }
    return true;
  }

  Pipeline* GetPipeline(uint16_t index);
  NrdPlane FindPlane(const nrd::ResourceDesc& resource, const NrdReferencePlanes& planes) const;
  bool PreparePass(const Dispatch& dispatch, const NrdReferencePlanes& planes, Frame::Pass& pass);
};

NrdDispatch::Frame::Frame() = default;
NrdDispatch::Frame::~Frame() = default;
NrdDispatch::NrdDispatch(std::unique_ptr<State> state) : state_(std::move(state)) {}
NrdDispatch::~NrdDispatch() = default;

std::unique_ptr<NrdDispatch> NrdDispatch::CreateReference(
    RenderDevice& device, RenderShaderFormat format, NrdApi api, std::shared_ptr<const void> module,
    uint16_t width, uint16_t height, const nrd::ReferenceSettings& settings, std::ostream* log,
    InspectShader inspect_shader) {
  if (!width || !height || (format != RenderShaderFormat::DXIL && format != RenderShaderFormat::SPIRV) ||
      !api.get_library_desc || !api.create_instance || !api.destroy_instance || !api.get_instance_desc ||
      !api.set_common_settings || !api.set_denoiser_settings || !api.get_compute_dispatches) {
    return Fail(log, "invalid device configuration or entry points");
  }
  const auto* library = api.get_library_desc();
  if (!library || library->versionMajor != 4 || library->versionMinor != 18 || library->versionBuild != 1 ||
      library->normalEncoding != nrd::NormalEncoding::R10_G10_B10_A2_UNORM ||
      library->roughnessEncoding != nrd::RoughnessEncoding::LINEAR) {
    return Fail(log, "incompatible library version or encodings");
  }
  if (log) {
    *log << "NRD " << int(library->versionMajor) << '.' << int(library->versionMinor) << '.'
         << int(library->versionBuild) << " normal=" << int(library->normalEncoding)
         << " roughness=" << int(library->roughnessEncoding)
         << " bytecode=" << (format == RenderShaderFormat::DXIL ? "DXIL" : "SPIR-V") << '\n';
  }

  auto state = std::unique_ptr<State>(new State{device, format, api, std::move(module), width, height,
                                               log, inspect_shader});
  if (format == RenderShaderFormat::SPIRV) state->shifts = library->spirvBindingOffsets;
  const nrd::DenoiserDesc denoiser{kReference, nrd::Denoiser::REFERENCE};
  if (api.create_instance({{}, &denoiser, 1}, state->instance) != nrd::Result::SUCCESS || !state->instance ||
      api.set_denoiser_settings(*state->instance, kReference, &settings) != nrd::Result::SUCCESS) {
    return Fail(log, "could not create REFERENCE instance");
  }
  state->desc = api.get_instance_desc(*state->instance);
  if (!state->desc) return Fail(log, "missing instance description");
  const auto& desc = *state->desc;
  if (!desc.shaderEntryPoint || desc.resourcesSpaceIndex >= kSpaceCount ||
      desc.constantBufferAndSamplersSpaceIndex >= kSpaceCount ||
      desc.resourcesSpaceIndex == desc.constantBufferAndSamplersSpaceIndex) {
    return Fail(log, "unsupported pipeline layout");
  }

  for (uint32_t i = 0; i < desc.samplersNum; ++i) {
    const auto sampler = desc.samplers[i];
    if (sampler != nrd::Sampler::NEAREST_CLAMP && sampler != nrd::Sampler::LINEAR_CLAMP) {
      return Fail(log, "unsupported sampler");
    }
    RenderSamplerDesc sampler_desc;
    sampler_desc.addressU = sampler_desc.addressV = sampler_desc.addressW = RenderTextureAddressMode::CLAMP;
    sampler_desc.minFilter = sampler_desc.magFilter =
        sampler == nrd::Sampler::NEAREST_CLAMP ? RenderFilter::NEAREST : RenderFilter::LINEAR;
    auto& created = state->samplers.emplace_back(device.createSampler(sampler_desc));
    if (!created) return Fail(log, "could not create sampler");
  }
  if (!state->AllocatePool(state->permanent, desc.permanentPool, desc.permanentPoolSize) ||
      !state->AllocatePool(state->transient, desc.transientPool, desc.transientPoolSize)) {
    return Fail(log, "could not allocate texture pool");
  }
  state->pipelines.resize(desc.pipelinesNum);
  return std::unique_ptr<NrdDispatch>(new NrdDispatch(std::move(state)));
}

Pipeline* NrdDispatch::State::GetPipeline(uint16_t index) {
  if (index >= pipelines.size()) return nullptr;
  if (pipelines[index]) return pipelines[index].get();

  auto pipeline = std::make_unique<Pipeline>();
  const auto& source = desc->pipelines[index];
  const auto& code = format == RenderShaderFormat::SPIRV ? source.computeShaderSPIRV : source.computeShaderDXIL;
  if (!code.bytecode || !code.size || (inspect_shader && !inspect_shader(source, code))) return nullptr;
  if (log) *log << "pipeline " << index << ' ' << source.shaderIdentifier << " entry=" << desc->shaderEntryPoint << '\n';
  auto bind = [&](uint32_t space, uint32_t binding, RenderDescriptorRangeType type, char reg) {
    const uint32_t slot = pipeline->sets[space].addRange({type, binding, 1, nullptr});
    if (log) *log << "  " << reg << " set/space=" << space << " binding/register=" << binding << " slot=" << slot << '\n';
    return Binding{space, slot};
  };

  const uint32_t resource_space = desc->resourcesSpaceIndex;
  const uint32_t constants_space = desc->constantBufferAndSamplersSpaceIndex;
  for (auto& set : pipeline->sets) set.begin();
  uint32_t texture_register = desc->resourcesBaseRegisterIndex + shifts.textureOffset;
  uint32_t storage_register = desc->resourcesBaseRegisterIndex + shifts.storageTextureAndBufferOffset;
  for (uint32_t i = 0; i < source.resourceRangesNum; ++i) {
    const auto& range = source.resourceRanges[i];
    for (uint32_t j = 0; j < range.descriptorsNum; ++j) {
      switch (range.descriptorType) {
        case nrd::DescriptorType::TEXTURE:
          pipeline->textures.push_back(bind(resource_space, texture_register++, RenderDescriptorRangeType::TEXTURE, 't'));
          break;
        case nrd::DescriptorType::STORAGE_TEXTURE:
          pipeline->textures.push_back(bind(resource_space, storage_register++, RenderDescriptorRangeType::READ_WRITE_TEXTURE, 'u'));
          break;
        default: return nullptr;
      }
    }
  }
  if (source.hasConstantData) {
    pipeline->constants = bind(constants_space, desc->constantBufferRegisterIndex + shifts.constantBufferOffset,
                               RenderDescriptorRangeType::CONSTANT_BUFFER, 'b');
  }
  for (uint32_t i = 0; i < samplers.size(); ++i) {
    pipeline->samplers.push_back(bind(constants_space, desc->samplersBaseRegisterIndex + shifts.samplerOffset + i,
                                      RenderDescriptorRangeType::SAMPLER, 's'));
  }
  RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  for (auto& set : pipeline->sets) {
    set.end();
    layout.addDescriptorSet(set);
  }
  layout.end();
  pipeline->layout = device.createPipelineLayout(layout.layoutDesc);
  auto shader = device.createShader(code.bytecode, code.size, desc->shaderEntryPoint, format);
  if (!pipeline->layout || !shader) return nullptr;
  // D3D12 and Vulkan take the local size from the bytecode.
  pipeline->compute = device.createComputePipeline({pipeline->layout.get(), shader.get(), 1, 1, 1});
  if (!pipeline->compute) return nullptr;
  pipelines[index] = std::move(pipeline);
  return pipelines[index].get();
}

NrdPlane NrdDispatch::State::FindPlane(const nrd::ResourceDesc& resource, const NrdReferencePlanes& planes) const {
  const size_t index = resource.indexInPool;
  switch (resource.type) {
    case nrd::ResourceType::IN_SIGNAL: return planes.input;
    case nrd::ResourceType::OUT_SIGNAL: return planes.output;
    case nrd::ResourceType::PERMANENT_POOL:
      if (index < permanent.size()) return {permanent[index].image.get(), permanent[index].view.get()};
      break;
    case nrd::ResourceType::TRANSIENT_POOL:
      if (index < transient.size()) return {transient[index].image.get(), transient[index].view.get()};
      break;
    default: break;
  }
  return {};
}

bool NrdDispatch::State::PreparePass(const Dispatch& dispatch, const NrdReferencePlanes& planes, Frame::Pass& pass) {
  pass.pipeline = GetPipeline(dispatch.pipeline);
  if (!pass.pipeline || dispatch.resources.size() != pass.pipeline->textures.size()) return false;
  const auto& pipeline = *pass.pipeline;
  for (size_t i = 0; i < pass.sets.size(); ++i) {
    pass.sets[i] = pipeline.sets[i].create(&device);
    if (!pass.sets[i]) return false;
  }
  for (size_t i = 0; i < pipeline.samplers.size(); ++i) {
    const auto [space, slot] = pipeline.samplers[i];
    pass.sets[space]->setSampler(slot, samplers[i].get());
  }
  uint64_t buffer_size = 0;
  if (desc->pipelines[dispatch.pipeline].hasConstantData) {
    if (dispatch.constants.empty()) return false;
    buffer_size = (uint64_t(desc->constantBufferMaxDataSize) + kConstantBufferAlignment - 1) &
                  ~uint64_t(kConstantBufferAlignment - 1);
    pass.constants = device.createBuffer(RenderBufferDesc::UploadBuffer(buffer_size, RenderBufferFlag::CONSTANT));
    void* mapped = pass.constants ? pass.constants->map() : nullptr;
    if (!mapped) return false;
    std::memset(mapped, 0, buffer_size);
    std::memcpy(mapped, dispatch.constants.data(), dispatch.constants.size());
    pass.constants->unmap();
    const auto [space, slot] = pipeline.constants;
    pass.sets[space]->setBuffer(slot, pass.constants.get(), buffer_size);
  }
  if (log) {
    *log << "pass " << dispatch.name << " pipeline=" << dispatch.pipeline << " grid=" << dispatch.grid_width
         << 'x' << dispatch.grid_height << " constants=" << dispatch.constants.size() << " cbv=" << buffer_size << '\n';
  }
  for (size_t i = 0; i < dispatch.resources.size(); ++i) {
    const auto& resource = dispatch.resources[i];
    const auto plane = FindPlane(resource, planes);
    if (!plane.texture || !plane.view ||
        std::ranges::any_of(pass.barriers, [&](const auto& barrier) { return barrier.texture == plane.texture; })) {
      return false;
    }
    const auto layout = resource.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE
                            ? RenderTextureLayout::GENERAL : RenderTextureLayout::SHADER_READ;
    const auto [space, slot] = pipeline.textures[i];
    pass.sets[space]->setTexture(slot, plane.texture, layout, plane.view);
    pass.barriers.emplace_back(plane.texture, layout);
    if (log) {
      *log << "  barrier " << ResourceName(resource.type) << '[' << resource.indexInPool << "] -> "
           << (layout == RenderTextureLayout::GENERAL ? "storage" : "sampled")
           << " set=" << space << " slot=" << slot << '\n';
    }
  }
  return true;
}

std::unique_ptr<NrdDispatch::Frame> NrdDispatch::Record(
    RenderCommandList& list, const nrd::CommonSettings& common, const NrdReferencePlanes& planes) {
  auto& state = *state_;
  if (!planes.input.texture || !planes.input.view) return Fail(state.log, "missing IN_SIGNAL");
  if (!planes.output.texture || !planes.output.view) return Fail(state.log, "missing OUT_SIGNAL");
  if (planes.input.texture == planes.output.texture) return Fail(state.log, "input and output alias");
  if (common.resourceSize[0] != state.width || common.resourceSize[1] != state.height) {
    return Fail(state.log, "resource size changed");
  }
  if (state.needs_restart && common.accumulationMode != nrd::AccumulationMode::CLEAR_AND_RESTART) {
    return Fail(state.log, "history requires CLEAR_AND_RESTART");
  }
  state.needs_restart = true;
  if (state.api.set_common_settings(*state.instance, common) != nrd::Result::SUCCESS) {
    return Fail(state.log, "common settings rejected");
  }
  const nrd::DispatchDesc* descs = nullptr;
  uint32_t count = 0;
  if (state.api.get_compute_dispatches(*state.instance, &kReference, 1, descs, count) != nrd::Result::SUCCESS ||
      !descs || !count) {
    return Fail(state.log, "no dispatches");
  }
  std::vector<Dispatch> dispatches;
  dispatches.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    const auto& desc = descs[i];
    if (desc.constantBufferDataSize > state.desc->constantBufferMaxDataSize ||
        (desc.constantBufferDataSize && !desc.constantBufferData) || (desc.resourcesNum && !desc.resources) ||
        !desc.gridWidth || !desc.gridHeight) {
      return Fail(state.log, "invalid dispatch");
    }
    auto& dispatch = dispatches.emplace_back(Dispatch{desc.name ? desc.name : "", {}, {}, desc.pipelineIndex,
                                                        desc.gridWidth, desc.gridHeight});
    if (desc.resourcesNum) dispatch.resources.assign(desc.resources, desc.resources + desc.resourcesNum);
    if (desc.constantBufferDataSize) {
      dispatch.constants.assign(desc.constantBufferData, desc.constantBufferData + desc.constantBufferDataSize);
    }
  }

  auto frame = std::unique_ptr<Frame>(new Frame());
  frame->passes_.resize(count);
  for (size_t i = 0; i < dispatches.size(); ++i) {
    if (!state.PreparePass(dispatches[i], planes, frame->passes_[i])) {
      return Fail(state.log, "could not prepare dispatch");
    }
  }
  for (size_t i = 0; i < dispatches.size(); ++i) {
    const auto& pass = frame->passes_[i];
    list.barriers(RenderBarrierStage::COMPUTE, pass.barriers);
    list.setComputePipelineLayout(pass.pipeline->layout.get());
    for (uint32_t space = 0; space < pass.sets.size(); ++space) {
      list.setComputeDescriptorSet(pass.sets[space].get(), space);
    }
    list.setPipeline(pass.pipeline->compute.get());
    list.dispatch(dispatches[i].grid_width, dispatches[i].grid_height, 1);
  }
  state.needs_restart = false;
  frame->output_ = planes.output;
  return frame;
}

}  // namespace mcla::gpu

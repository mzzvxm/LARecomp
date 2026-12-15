#include "nrd_dispatch.h"

#include <plume_render_interface_builders.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <ostream>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mcla::gpu {
namespace {

using namespace plume;
constexpr nrd::Identifier kDenoiserId = 0;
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

struct ExternalResource {
  nrd::ResourceType type;
  NrdPlane plane;
  bool output = false;
};

const char* ResourceName(nrd::ResourceType type) {
  switch (type) {
    case nrd::ResourceType::IN_SIGNAL: return "IN_SIGNAL";
    case nrd::ResourceType::OUT_SIGNAL: return "OUT_SIGNAL";
    case nrd::ResourceType::IN_MV: return "IN_MV";
    case nrd::ResourceType::IN_NORMAL_ROUGHNESS: return "IN_NORMAL_ROUGHNESS";
    case nrd::ResourceType::IN_VIEWZ: return "IN_VIEWZ";
    case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST: return "IN_DIFF_RADIANCE_HITDIST";
    case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST: return "OUT_DIFF_RADIANCE_HITDIST";
    case nrd::ResourceType::IN_DIFF_SH0: return "IN_DIFF_SH0";
    case nrd::ResourceType::IN_DIFF_SH1: return "IN_DIFF_SH1";
    case nrd::ResourceType::OUT_DIFF_SH0: return "OUT_DIFF_SH0";
    case nrd::ResourceType::OUT_DIFF_SH1: return "OUT_DIFF_SH1";
    case nrd::ResourceType::IN_PENUMBRA: return "IN_PENUMBRA";
    case nrd::ResourceType::OUT_SHADOW_TRANSLUCENCY: return "OUT_SHADOW_TRANSLUCENCY";
    case nrd::ResourceType::PERMANENT_POOL: return "permanent";
    case nrd::ResourceType::TRANSIENT_POOL: return "transient";
    default: return "unknown";
  }
}

RenderFormat PoolFormat(nrd::Format format) {
  switch (format) {
    case nrd::Format::R8_UNORM: return RenderFormat::R8_UNORM;
    case nrd::Format::R8_UINT: return RenderFormat::R8_UINT;
    case nrd::Format::RG8_UNORM: return RenderFormat::R8G8_UNORM;
    case nrd::Format::RGBA8_UNORM: return RenderFormat::R8G8B8A8_UNORM;
    case nrd::Format::R16_UINT: return RenderFormat::R16_UINT;
    case nrd::Format::R16_UNORM: return RenderFormat::R16_UNORM;
    case nrd::Format::R16_SFLOAT: return RenderFormat::R16_FLOAT;
    case nrd::Format::R32_UINT: return RenderFormat::R32_UINT;
    case nrd::Format::R32_SFLOAT: return RenderFormat::R32_FLOAT;
    case nrd::Format::RGBA16_SFLOAT: return RenderFormat::R16G16B16A16_FLOAT;
    case nrd::Format::RGBA32_SFLOAT: return RenderFormat::R32G32B32A32_FLOAT;
    case nrd::Format::R10_G10_B10_A2_UNORM: return RenderFormat::R10G10B10A2_UNORM;
    default: return RenderFormat::UNKNOWN;
  }
}

void AddBytes(NrdAllocationBytes& bytes, uint64_t logical, std::optional<uint64_t> allocated) {
  bytes.logical += logical;
  if (allocated) bytes.allocated = bytes.allocated.value_or(0) + *allocated;
}

std::nullptr_t Fail(std::ostream* log, const char* message) {
  if (log) *log << "NRD: " << message << '\n';
  return nullptr;
}

}  // namespace

std::optional<nrd::AccumulationMode> NrdAccumulationModeFor(nrd::Denoiser denoiser, denoiser_history::Mode mode) {
  using denoiser_history::Mode;
  using nrd::AccumulationMode;
  using nrd::Denoiser;
  switch (mode) {
    case Mode::kSkip: return std::nullopt;
    case Mode::kContinue: return AccumulationMode::CONTINUE;
    case Mode::kClearAndRestart: return AccumulationMode::CLEAR_AND_RESTART;
    case Mode::kRestart:
      // REBLUR 4.18.1 needs a clear because diffuse still blends old history on RESTART
      // (Source/Reblur.cpp:374-375, Shaders/REBLUR_Common.hlsli:16, Shaders/REBLUR_TemporalAccumulation.cs.hlsl:310-311,903,949).
      if (denoiser >= Denoiser::REBLUR_DIFFUSE && denoiser <= Denoiser::REBLUR_DIFFUSE_DIRECTIONAL_OCCLUSION) {
        return AccumulationMode::CLEAR_AND_RESTART;
      }
      return AccumulationMode::RESTART;
  }
  return std::nullopt;
}

struct NrdDispatch::ExternalPlanes {
  std::span<const ExternalResource> resources;
  NrdPlane output;
};

struct NrdDispatch::Frame::Pass {
  const Pipeline* pipeline = nullptr;
  std::string name;
  std::unique_ptr<RenderBuffer> constants;
  std::array<std::unique_ptr<RenderDescriptorSet>, kSpaceCount> sets;
  std::vector<RenderTextureBarrier> barriers;
};

struct NrdDispatch::State {
  enum class History { Restart, AwaitingSubmission, Ready, Discarded };

  RenderDevice& device;
  RenderShaderFormat format;
  NrdApi api;
  std::shared_ptr<const void> module;
  uint16_t width;
  uint16_t height;
  nrd::Denoiser denoiser;
  NrdAllocationProbe allocation_probe;
  std::ostream* log;
  InspectShader inspect_shader;
  nrd::Instance* instance = nullptr;
  const nrd::InstanceDesc* desc = nullptr;
  nrd::SPIRVBindingOffsets shifts{};
  // Declared before the pipelines: their layouts hold these samplers and are destroyed first.
  std::vector<std::unique_ptr<RenderSampler>> samplers;
  std::vector<Texture> permanent;
  std::vector<Texture> transient;
  std::vector<std::unique_ptr<Pipeline>> pipelines;
  NrdPoolBytes pool_bytes;
  History history = History::Restart;
  // Why the last Record call returned nothing. A literal that outlives the instance, or null.
  const char* failure = nullptr;
  // Debug: refuse the set of the dispatch at kInjectedFaultPass while this is on (the passes before it have their sets, as in a real shortage).
  bool inject_set_failure = false;
  static constexpr uint32_t kInjectedFaultPass = 3;

  std::nullptr_t Reject(const char* message) {
    failure = message;
    return Fail(log, message);
  }

  ~State() {
    if (instance) api.destroy_instance(*instance);
  }

  bool AllocatePool(std::vector<Texture>& pool, const nrd::TextureDesc* textures, uint32_t count,
                    NrdAllocationBytes& bytes) {
    pool.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
      const auto& tex = textures[i];
      const auto format = PoolFormat(tex.format);
      if (format == RenderFormat::UNKNOWN || !tex.downsampleFactor) return false;
      const uint32_t factor = tex.downsampleFactor;
      const uint32_t w = (width + factor - 1) / factor;
      const uint32_t h = (height + factor - 1) / factor;
      auto& texture = pool.emplace_back();
      texture.image = device.createTexture(RenderTextureDesc::Texture2D(
          w, h, 1, format, RenderTextureFlag::STORAGE | RenderTextureFlag::UNORDERED_ACCESS));
      if (!texture.image) return false;
      texture.view = texture.image->createTextureView(RenderTextureViewDesc::Texture2D(format));
      if (!texture.view) return false;
      AddBytes(bytes, uint64_t(w) * h * RenderFormatSize(format),
               allocation_probe.texture ? std::optional(allocation_probe.texture(*texture.image)) : std::nullopt);
    }
    return true;
  }

  Pipeline* GetPipeline(uint16_t index);
  NrdPlane FindPlane(const nrd::ResourceDesc& resource, const ExternalPlanes& planes) const;
  bool PreparePass(const Dispatch& dispatch, const ExternalPlanes& planes, Frame::Pass& pass,
                   NrdAllocationBytes& upload_bytes, const NrdRecordOptions& options, uint32_t pass_index);
};

NrdDispatch::Frame::Frame() = default;
NrdDispatch::Frame::~Frame() {
  if (!awaiting_submission_) return;
  // Plume tracks image states while recording. A discarded list leaves those
  // tracked states ahead of the GPU, including the states of the NRD pools.
  state_->history = State::History::Discarded;
}

void NrdDispatch::Frame::MarkSubmitted() {
  if (!awaiting_submission_) return;
  awaiting_submission_ = false;
  state_->history = State::History::Ready;
}

uint32_t NrdDispatch::Frame::dispatch_count() const { return uint32_t(passes_.size()); }
NrdPoolBytes NrdDispatch::Frame::pool_bytes() const { return state_->pool_bytes; }

std::optional<NrdGpuTiming> NrdDispatch::Frame::ReadTiming() {
  if (!timestamps_) return std::nullopt;
  timestamps_->queryResults();
  const auto* values = timestamps_->getResults();
  if (!values || values[passes_.size()] <= values[0]) return std::nullopt;
  NrdGpuTiming result;
  result.total_nanoseconds = values[passes_.size()] - values[0];
  result.passes.reserve(passes_.size());
  for (size_t i = 0; i < passes_.size(); ++i) {
    if (values[i + 1] < values[i]) return std::nullopt;
    result.passes.push_back({passes_[i].name, values[i + 1] - values[i]});
  }
  return result;
}

NrdDispatch::NrdDispatch(std::shared_ptr<State> state) : state_(std::move(state)) {}
NrdDispatch::~NrdDispatch() = default;
const char* NrdDispatch::last_failure() const { return state_->failure; }
void NrdDispatch::NoteFailure(const char* reason) { state_->failure = reason; }
void NrdDispatch::InjectSetFailure(bool on) { state_->inject_set_failure = on; }

std::unique_ptr<NrdDispatch> NrdDispatch::CreateReference(
    RenderDevice& device, RenderShaderFormat format, NrdApi api, std::shared_ptr<const void> module,
    uint16_t width, uint16_t height, const nrd::ReferenceSettings& settings, std::ostream* log,
    InspectShader inspect_shader) {
  return Create(device, format, api, std::move(module), width, height, nrd::Denoiser::REFERENCE, &settings,
                {}, log, inspect_shader);
}

std::unique_ptr<NrdDispatch> NrdDispatch::CreateDiffuse(
    RenderDevice& device, RenderShaderFormat format, NrdApi api, std::shared_ptr<const void> module,
    uint16_t width, uint16_t height, const nrd::ReblurSettings& settings, NrdAllocationProbe probe,
    std::ostream* log, InspectShader inspect_shader, bool spherical_harmonics) {
  const auto method = spherical_harmonics ? nrd::Denoiser::REBLUR_DIFFUSE_SH : nrd::Denoiser::REBLUR_DIFFUSE;
  return Create(device, format, api, std::move(module), width, height, method, &settings, probe, log, inspect_shader);
}

std::unique_ptr<NrdDispatch> NrdDispatch::CreateSigma(
    RenderDevice& device, RenderShaderFormat format, NrdApi api, std::shared_ptr<const void> module,
    uint16_t width, uint16_t height, std::ostream* log) {
  const nrd::SigmaSettings settings;
  return Create(device, format, api, std::move(module), width, height,
                nrd::Denoiser::SIGMA_SHADOW, &settings, {}, log, nullptr);
}

std::unique_ptr<NrdDispatch> NrdDispatch::CreateOcclusion(
    RenderDevice& device, RenderShaderFormat format, NrdApi api, std::shared_ptr<const void> module,
    uint16_t width, uint16_t height, const nrd::ReblurSettings& settings, std::ostream* log) {
  return Create(device, format, api, std::move(module), width, height,
                nrd::Denoiser::REBLUR_DIFFUSE_OCCLUSION, &settings, {}, log, nullptr);
}

std::unique_ptr<NrdDispatch> NrdDispatch::Create(
    RenderDevice& device, RenderShaderFormat format, NrdApi api, std::shared_ptr<const void> module,
    uint16_t width, uint16_t height, nrd::Denoiser method, const void* settings, NrdAllocationProbe probe,
    std::ostream* log, InspectShader inspect_shader) {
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

  auto state = std::shared_ptr<State>(new State{device, format, api, std::move(module), width, height, method,
                                               probe, log, inspect_shader});
  if (format == RenderShaderFormat::SPIRV) state->shifts = library->spirvBindingOffsets;
  const nrd::DenoiserDesc denoiser{kDenoiserId, method};
  if (api.create_instance({{}, &denoiser, 1}, state->instance) != nrd::Result::SUCCESS || !state->instance ||
      api.set_denoiser_settings(*state->instance, kDenoiserId, settings) != nrd::Result::SUCCESS) {
    return Fail(log, "could not create denoiser instance");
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
  if (!state->AllocatePool(state->permanent, desc.permanentPool, desc.permanentPoolSize, state->pool_bytes.permanent) ||
      !state->AllocatePool(state->transient, desc.transientPool, desc.transientPoolSize, state->pool_bytes.transient)) {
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
  // NRD's two samplers never change, so they are part of the pipeline layout: D3D12 makes them static samplers and
  // Vulkan immutable ones. No descriptor set takes a slot from the sampler heap for them, however many instances
  // and dispatches a frame has. One call a sampler: the array form gives every static sampler the same register.
  if (format == RenderShaderFormat::DXIL && !samplers.empty() && !source.hasConstantData) {
    // D3D12 reserves view slots for immutable samplers but leaves them out of the root table. A set of nothing else has
    // no table to bind them: NRD gives every pipeline constant data, and one that does not is refused here.
    return nullptr;
  }
  for (uint32_t i = 0; i < samplers.size(); ++i) {
    const uint32_t binding = desc->samplersBaseRegisterIndex + shifts.samplerOffset + i;
    pipeline->sets[constants_space].addImmutableSampler(binding, samplers[i].get());
    if (log) *log << "  s set/space=" << constants_space << " binding/register=" << binding << " immutable\n";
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

NrdPlane NrdDispatch::State::FindPlane(const nrd::ResourceDesc& resource, const ExternalPlanes& planes) const {
  const size_t index = resource.indexInPool;
  switch (resource.type) {
    case nrd::ResourceType::PERMANENT_POOL:
      if (index < permanent.size()) return {permanent[index].image.get(), permanent[index].view.get()};
      break;
    case nrd::ResourceType::TRANSIENT_POOL:
      if (index < transient.size()) return {transient[index].image.get(), transient[index].view.get()};
      break;
    default:
      const auto entry = std::ranges::find(planes.resources, resource.type, &ExternalResource::type);
      if (entry != planes.resources.end()) return entry->plane;
      break;
  }
  return {};
}

bool NrdDispatch::State::PreparePass(const Dispatch& dispatch, const ExternalPlanes& planes, Frame::Pass& pass,
                                    NrdAllocationBytes& upload_bytes, const NrdRecordOptions& options,
                                    uint32_t pass_index) {
  pass.pipeline = GetPipeline(dispatch.pipeline);
  if (!pass.pipeline || dispatch.resources.size() != pass.pipeline->textures.size()) {
    failure = "NRD pipeline could not be made";
    return false;
  }
  const auto& pipeline = *pass.pipeline;
  pass.name = dispatch.name;
  for (size_t i = 0; i < pass.sets.size(); ++i) {
    // The device gives no set when its descriptor heap or pool is full. Nothing may be written through a set that is not there.
    pass.sets[i] = inject_set_failure && pass_index == kInjectedFaultPass ? nullptr : pipeline.sets[i].create(&device);
    if (!pass.sets[i]) {
      failure = "descriptor set could not be allocated (descriptor heap or pool full)";
      return false;
    }
  }
  uint64_t buffer_size = 0;
  if (desc->pipelines[dispatch.pipeline].hasConstantData) {
    if (dispatch.constants.empty()) {
      failure = "dispatch has no constant data";
      return false;
    }
    buffer_size = (uint64_t(desc->constantBufferMaxDataSize) + kConstantBufferAlignment - 1) &
                  ~uint64_t(kConstantBufferAlignment - 1);
    pass.constants = device.createBuffer(RenderBufferDesc::UploadBuffer(buffer_size, RenderBufferFlag::CONSTANT));
    void* mapped = pass.constants ? pass.constants->map() : nullptr;
    if (!mapped) {
      failure = "constant buffer could not be made";
      return false;
    }
    std::memset(mapped, 0, buffer_size);
    std::memcpy(mapped, dispatch.constants.data(), dispatch.constants.size());
    pass.constants->unmap();
    AddBytes(upload_bytes, buffer_size,
             allocation_probe.buffer ? std::optional(allocation_probe.buffer(*pass.constants)) : std::nullopt);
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
    if (!plane.texture || !plane.view) {
      failure = "a guide or output image is missing";
      return false;
    }
    const auto layout = resource.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE
                            ? RenderTextureLayout::GENERAL : RenderTextureLayout::SHADER_READ;
    const auto [space, slot] = pipeline.textures[i];
    const auto prior = std::ranges::find(pass.barriers, plane.texture, &RenderTextureBarrier::texture);
    if (prior != pass.barriers.end() && prior->layout != layout) {
      failure = "an image is used in two layouts by one dispatch";
      return false;
    }
    pass.sets[space]->setTexture(slot, plane.texture, layout, plane.view);
    if (prior == pass.barriers.end()) pass.barriers.emplace_back(plane.texture, layout);
    if (log) {
      *log << "  barrier " << ResourceName(resource.type) << '[' << resource.indexInPool << "] -> "
           << (layout == RenderTextureLayout::GENERAL ? "storage" : "sampled")
           << " set=" << space << " slot=" << slot << '\n';
    }
  }
  if (options.test_finish_pass && !options.test_finish_pass(options.test_context, pass_index)) {
    failure = "stopped by the test";
    return false;
  }
  return true;
}

std::unique_ptr<NrdDispatch::Frame> NrdDispatch::Record(
    RenderCommandList& list, const nrd::CommonSettings& common, const NrdReferencePlanes& planes) {
  state_->failure = nullptr;
  if (state_->denoiser != nrd::Denoiser::REFERENCE) return state_->Reject("expected REFERENCE instance");
  const ExternalResource resources[] = {
      {nrd::ResourceType::IN_SIGNAL, planes.input}, {nrd::ResourceType::OUT_SIGNAL, planes.output, true}};
  return RecordPasses(list, common, {resources, planes.output}, {});
}

std::unique_ptr<NrdDispatch::Frame> NrdDispatch::RecordDiffuse(
    RenderCommandList& list, const nrd::CommonSettings& common, const NrdDiffusePlanes& planes,
    const NrdRecordOptions& options) {
  state_->failure = nullptr;
  const bool sh = state_->denoiser == nrd::Denoiser::REBLUR_DIFFUSE_SH;
  if (!sh && state_->denoiser != nrd::Denoiser::REBLUR_DIFFUSE) return state_->Reject("expected diffuse REBLUR instance");
  using enum nrd::ResourceType;
  const ExternalResource resources[] = {
      {IN_MV, planes.motion}, {IN_NORMAL_ROUGHNESS, planes.normal_roughness}, {IN_VIEWZ, planes.view_z},
      {sh ? IN_DIFF_SH0 : IN_DIFF_RADIANCE_HITDIST, planes.radiance_hit_distance},
      {sh ? OUT_DIFF_SH0 : OUT_DIFF_RADIANCE_HITDIST, planes.output, true},
      {IN_DIFF_SH1, planes.direction}, {OUT_DIFF_SH1, planes.output_direction, true}};
  if (sh && (!planes.direction.texture || !planes.direction.view ||
             !planes.output_direction.texture || !planes.output_direction.view))
    return state_->Reject("missing diffuse SH coefficient plane");
  const auto active = std::span(resources).first(sh ? std::size(resources) : std::size(resources) - 2);
  return RecordPasses(list, common, {active, planes.output}, options);
}

std::unique_ptr<NrdDispatch::Frame> NrdDispatch::RecordSigma(
    RenderCommandList& list, const nrd::CommonSettings& common, const nrd::SigmaSettings& settings,
    const NrdSigmaPlanes& planes, const NrdRecordOptions& options, bool history_free) {
  state_->failure = nullptr;
  if (state_->denoiser != nrd::Denoiser::SIGMA_SHADOW) return state_->Reject("expected shadow SIGMA instance");
  if (history_free && (settings.maxStabilizedFrameNum != 0 ||
      common.accumulationMode != nrd::AccumulationMode::CLEAR_AND_RESTART)) {
    return state_->Reject("reused SIGMA requires clear history and zero stabilization");
  }
  using enum nrd::ResourceType;
  const ExternalResource resources[] = {
      {IN_MV, planes.motion}, {IN_NORMAL_ROUGHNESS, planes.normal_roughness}, {IN_VIEWZ, planes.view_z},
      {IN_PENUMBRA, planes.penumbra}, {OUT_SHADOW_TRANSLUCENCY, planes.output, true}};
  return RecordPasses(list, common, {resources, planes.output}, options, &settings, history_free);
}

std::unique_ptr<NrdDispatch::Frame> NrdDispatch::RecordOcclusion(
    RenderCommandList& list, const nrd::CommonSettings& common, const NrdOcclusionPlanes& planes,
    const NrdRecordOptions& options) {
  state_->failure = nullptr;
  if (state_->denoiser != nrd::Denoiser::REBLUR_DIFFUSE_OCCLUSION)
    return state_->Reject("expected occlusion REBLUR instance");
  using enum nrd::ResourceType;
  const ExternalResource resources[] = {
      {IN_MV, planes.motion}, {IN_NORMAL_ROUGHNESS, planes.normal_roughness}, {IN_VIEWZ, planes.view_z},
      {IN_DIFF_HITDIST, planes.hit_distance}, {OUT_DIFF_HITDIST, planes.output, true}};
  return RecordPasses(list, common, {resources, planes.output}, options);
}

std::unique_ptr<NrdDispatch::Frame> NrdDispatch::RecordPasses(
    RenderCommandList& list, const nrd::CommonSettings& common, const ExternalPlanes& planes,
    const NrdRecordOptions& options, const void* denoiser_settings, bool history_free) {
  auto& state = *state_;
  if (state.history == State::History::Discarded) return state.Reject("recording discarded. Recreate dispatcher and clear history");
  if (state.history == State::History::AwaitingSubmission) return state.Reject("previous recording awaits submission");
  for (const auto& [type, plane, output] : planes.resources) {
    if (!plane.texture || !plane.view) {
      if (state.log) *state.log << "NRD: missing " << ResourceName(type) << '\n';
      state.failure = "a guide or output image is missing";
      return {};
    }
  }
  for (const auto& output : planes.resources) {
    if (!output.output) continue;
    const auto alias = std::ranges::find_if(planes.resources, [&](const ExternalResource& other) {
      return &output != &other && output.plane.texture == other.plane.texture;
    });
    if (alias != planes.resources.end()) return state.Reject("input and output alias");
  }
  if (common.resourceSize[0] != state.width || common.resourceSize[1] != state.height) {
    return state.Reject("resource size changed");
  }
  if (state.history == State::History::Restart && common.accumulationMode != nrd::AccumulationMode::CLEAR_AND_RESTART) {
    return state.Reject("history requires CLEAR_AND_RESTART");
  }
  state.history = State::History::Restart;
  if (denoiser_settings &&
      state.api.set_denoiser_settings(*state.instance, kDenoiserId, denoiser_settings) != nrd::Result::SUCCESS) {
    return state.Reject("denoiser settings rejected");
  }
  if (state.api.set_common_settings(*state.instance, common) != nrd::Result::SUCCESS) {
    return state.Reject("common settings rejected");
  }
  const nrd::DispatchDesc* descs = nullptr;
  uint32_t count = 0;
  if (state.api.get_compute_dispatches(*state.instance, &kDenoiserId, 1, descs, count) != nrd::Result::SUCCESS ||
      !descs || !count) {
    return state.Reject("no dispatches");
  }
  std::vector<Dispatch> dispatches;
  dispatches.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    const auto& desc = descs[i];
    if (desc.constantBufferDataSize > state.desc->constantBufferMaxDataSize ||
        (desc.constantBufferDataSize && !desc.constantBufferData) || (desc.resourcesNum && !desc.resources) ||
        !desc.gridWidth || !desc.gridHeight) {
      return state.Reject("invalid dispatch");
    }
    auto& dispatch = dispatches.emplace_back(Dispatch{desc.name ? desc.name : "", {}, {}, desc.pipelineIndex,
                                                        desc.gridWidth, desc.gridHeight});
    if (desc.resourcesNum) dispatch.resources.assign(desc.resources, desc.resources + desc.resourcesNum);
    if (desc.constantBufferDataSize) {
      dispatch.constants.assign(desc.constantBufferData, desc.constantBufferData + desc.constantBufferDataSize);
    }
  }

  auto frame = std::unique_ptr<Frame>(new Frame());
  frame->state_ = state_;
  frame->external_planes_ = options.planes;
  frame->passes_.resize(count);
  for (uint32_t i = 0; i < count; ++i) {
    if (!state.PreparePass(dispatches[i], planes, frame->passes_[i], frame->upload_bytes_, options, i)) {
      return state.Reject(state.failure ? state.failure : "could not prepare dispatch");
    }
  }
  if (options.timestamps) {
    frame->timestamps_ = state.device.createQueryPool(count + 1);
    if (!frame->timestamps_) return state.Reject("could not allocate timestamps");
    list.resetQueryPool(frame->timestamps_.get(), 0, count + 1);
  }
  std::unordered_map<RenderTexture*, RenderTextureLayout> last_use;
  for (size_t i = 0; i < dispatches.size(); ++i) {
    const auto& pass = frame->passes_[i];
    if (frame->timestamps_) list.writeTimestamp(frame->timestamps_.get(), uint32_t(i));
    for (const auto& barrier : pass.barriers) {
      auto [entry, inserted] = last_use.try_emplace(barrier.texture, barrier.layout);
      if (!inserted && entry->second == RenderTextureLayout::GENERAL && barrier.layout == RenderTextureLayout::GENERAL) {
        ++frame->same_layout_writes_;
        if (state.log) *state.log << "  storage -> storage dependency before " << pass.name << '\n';
      }
      entry->second = barrier.layout;
    }
    list.barriers(RenderBarrierStage::COMPUTE, pass.barriers);
    list.setComputePipelineLayout(pass.pipeline->layout.get());
    for (uint32_t space = 0; space < pass.sets.size(); ++space) {
      list.setComputeDescriptorSet(pass.sets[space].get(), space);
    }
    list.setPipeline(pass.pipeline->compute.get());
    list.dispatch(dispatches[i].grid_width, dispatches[i].grid_height, 1);
  }
  if (frame->timestamps_) list.writeTimestamp(frame->timestamps_.get(), count);
  if (!history_free) {
    state.history = State::History::AwaitingSubmission;
    frame->awaiting_submission_ = true;
  }
  frame->output_ = planes.output;
  return frame;
}

}  // namespace mcla::gpu

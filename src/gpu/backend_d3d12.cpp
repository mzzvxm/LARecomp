// MCLA GPU renderer -- the D3D12 half of backend.h: one of the two translation
// units that reach past the Plume interface into a backend's own objects (the
// other is backend_vulkan.cpp). See backend.h for why each call exists.
//
// Design followed (not copied): reblue gpu/device.cpp CreateHostBuffer/
// CreateHostTexture/DescribeBackend/MemoryUsage and reeot gpu/device.cpp
// ReportCreationFailure, both BSD-3-Clause.

#include "backend_impl.h"

#include "dred_format.h"
#include "present_rules.h"
#include "swap_chain_rules.h"
#include "temporal_dlss.h"
#include "thread_load.h"
#include "uma_budget.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include <dxgi1_6.h>
#include <wrl/client.h>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include <plume_d3d12.h>

#include "d3d12_query_readback.h"

namespace plume {
extern std::unique_ptr<RenderInterface> CreateD3D12Interface();
}  // namespace plume

namespace mcla::gpu::backend::d3d12 {

bool EnableDebugLayer() {
  ID3D12Debug* debug = nullptr;
  if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))) || !debug) {
    REXLOG_ERROR("[gpu] D3D12 debug layer requested but D3D12GetDebugInterface failed "
                 "(Graphics Tools optional feature not installed?)");
    return false;
  }
  debug->EnableDebugLayer();
  if (larecomp::settings::mcla_gpu_gpu_based_validation.Get()) {
    ID3D12Debug1* debug1 = nullptr;
    const HRESULT hr = debug->QueryInterface(IID_PPV_ARGS(&debug1));
    if (FAILED(hr) || !debug1) {
      REXLOG_ERROR("[gpu] GPU-based validation requested but ID3D12Debug1 is unavailable "
                   "({:#010x})",
                   static_cast<uint32_t>(hr));
      debug->Release();
      return false;
    }
    debug1->SetEnableGPUBasedValidation(TRUE);
    debug1->Release();
    REXLOG_INFO("[gpu] D3D12 GPU-based validation enabled before device creation");
  }
  debug->Release();
  return true;
}

namespace {

void __stdcall OnD3D12DebugMessage(D3D12_MESSAGE_CATEGORY category,
                                   D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                                   LPCSTR description, void*) {
  switch (severity) {
    case D3D12_MESSAGE_SEVERITY_CORRUPTION:
    case D3D12_MESSAGE_SEVERITY_ERROR:
      PipelineDebugCapture::Append(description);
      REXLOG_ERROR("[gpu] D3D12 debug layer (category {}, id {}): {}",
                   static_cast<int>(category), static_cast<int>(id),
                   description ? description : "");
      break;
    case D3D12_MESSAGE_SEVERITY_WARNING:
      PipelineDebugCapture::Append(description);
      REXLOG_WARN("[gpu] D3D12 debug layer (category {}, id {}): {}", static_cast<int>(category),
                  static_cast<int>(id), description ? description : "");
      break;
    default:
      break;
  }
}

}  // namespace

void InstallDebugMessageSink(plume::RenderDevice* device, bool requested) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return;
  }
  ID3D12InfoQueue1* queue = nullptr;
  if (FAILED(dev->d3d->QueryInterface(IID_PPV_ARGS(&queue))) || !queue) {
    if (requested) {
      REXLOG_ERROR("[gpu] the D3D12 debug layer is not active on this device (no ID3D12InfoQueue1): "
                   "its messages cannot be logged");
    }
    return;
  }
  // Notes this renderer produces by design, kept out so that what is left is
  // worth reading (the callback honours the storage filter):
  // - CLEAR{RENDERTARGET,DEPTHSTENCIL}VIEW_MISMATCHINGCLEARVALUE: the EDRAM
  //   targets have no optimized clear value -- the guest clears them to
  //   whatever each frame needs -- so every clear carries this performance note;
  // - CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET: a pixel shader that
  //   writes a colour slot its pass has no target in; the layer itself says
  //   writes to an unbound target are discarded, and the shader is still needed
  //   for what it discards and the depth it leaves.
  D3D12_MESSAGE_ID denied[] = {
      D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,
      D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE,
      D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET,
  };
  D3D12_INFO_QUEUE_FILTER filter = {};
  filter.DenyList.NumIDs = UINT(std::size(denied));
  filter.DenyList.pIDList = denied;
  if (FAILED(queue->PushStorageFilter(&filter))) {
    REXLOG_WARN("[gpu] could not filter the D3D12 debug layer's by-design notes");
  }
  DWORD cookie = 0;
  const HRESULT hr = queue->RegisterMessageCallback(&OnD3D12DebugMessage,
                                                    D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr,
                                                    &cookie);
  // The callback belongs to the device's queue and lives as long as the device.
  queue->Release();
  if (FAILED(hr)) {
    REXLOG_ERROR("[gpu] could not register the D3D12 debug message callback ({:#010x})",
                 static_cast<uint32_t>(hr));
    return;
  }
  REXLOG_INFO("[gpu] D3D12 debug layer messages (warnings and errors) go to this log");
}

void* CaptureDebugDevice(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return nullptr;
  }
  ID3D12DebugDevice* debug_device = nullptr;
  if (FAILED(dev->d3d->QueryInterface(IID_PPV_ARGS(&debug_device)))) {
    return nullptr;
  }
  return debug_device;
}

void ReportLiveObjects(void* debug_device) {
  auto* d = static_cast<ID3D12DebugDevice*>(debug_device);
  REXLOG_INFO("[gpu] D3D12 objects still alive after the renderer released everything (the "
              "device itself is held by this report):");
  d->ReportLiveDeviceObjects(D3D12_RLDO_DETAIL | D3D12_RLDO_IGNORE_INTERNAL);
  d->Release();
}

void ReleaseDebugDevice(void* debug_device) {
  static_cast<ID3D12DebugDevice*>(debug_device)->Release();
}

#if defined(LARECOMP_HAS_DLSS) && defined(LARECOMP_PLUME_D3D12_PRESENT_HOOK)
namespace {

// NVIDIA Streamline's wrapper of the swap chain (temporal_dlss.h): it can only go in once
// Streamline has finished starting, seconds after the swap chain was made, so Plume asks before
// every present. With nothing to do this is one atomic read.
void UpgradeSwapChainAtPresent(void*, IDXGISwapChain1** swap_chain) {
  if (!dlss::SwapChainUpgradePending() || !*swap_chain) {
    return;
  }
  IDXGISwapChain1* native = *swap_chain;
  void* wrapper = native;
  if (dlss::UpgradeSwapChain(&wrapper)) {
    *swap_chain = static_cast<IDXGISwapChain1*>(wrapper);
    native->Release();  // the wrapper holds a reference of its own to it
  }
}

}  // namespace
#endif

std::unique_ptr<plume::RenderInterface> CreateInterface() {
#if defined(LARECOMP_HAS_DLSS) && defined(LARECOMP_PLUME_D3D12_PRESENT_HOOK)
  plume::D3D12InterfaceHooks hooks;
  hooks.upgradeSwapChainAtPresent = &UpgradeSwapChainAtPresent;
  return plume::CreateD3D12Interface(hooks);
#else
  return plume::CreateD3D12Interface();
#endif
}

// The DXGI factory a swap chain is made with is Plume's interface's member, read when the chain is made
// (plume_d3d12.cpp D3D12SwapChain's constructor): a wrapper of it in its place for the call gives a chain
// that is the wrapper's (NVIDIA Streamline's proxy factory, for DLSS frame generation).
// CHECK: Plume keeps no other use of the factory while a swap chain is made (the constructor calls its
// CreateSwapChainForHwnd and MakeWindowAssociation only), and the wrapper answers both.
bool BeginSwapChainFactory(plume::RenderDevice* device, bool (*wrap)(void** factory), void** original,
                           void** wrapper) {
  auto* d3d_device = static_cast<plume::D3D12Device*>(device);
  if (!wrap || !d3d_device || !d3d_device->renderInterface ||
      !d3d_device->renderInterface->dxgiFactory) {
    return false;
  }
  void* factory = d3d_device->renderInterface->dxgiFactory;
  void* proxy = factory;
  if (!wrap(&proxy) || !proxy || proxy == factory) {
    return false;
  }
  *original = factory;
  *wrapper = proxy;
  d3d_device->renderInterface->dxgiFactory = static_cast<IDXGIFactory4*>(proxy);
  return true;
}

void EndSwapChainFactory(plume::RenderDevice* device, void* original, void* wrapper) {
  auto* d3d_device = static_cast<plume::D3D12Device*>(device);
  if (d3d_device && d3d_device->renderInterface) {
    d3d_device->renderInterface->dxgiFactory = static_cast<IDXGIFactory4*>(original);
  }
  // The wrapper's own reference; it holds one of the factory's, which it gives back.
  static_cast<IUnknown*>(wrapper)->Release();
}

bool IsNullBacked(const plume::RenderTexture* texture) {
  return !texture || static_cast<const plume::D3D12Texture*>(texture)->d3d == nullptr;
}

bool IsNullBacked(const plume::RenderTextureView* view) {
  // A CPU-side view description; it only names its texture.
  return !view || static_cast<const plume::D3D12TextureView*>(view)->texture == nullptr;
}

bool IsNullBacked(const plume::RenderBuffer* buffer) {
  return !buffer || static_cast<const plume::D3D12Buffer*>(buffer)->d3d == nullptr;
}

std::string DescribeGraphicsPipelineFailure(const plume::RenderPipeline& pipeline) {
  // The native result is available with Plume's graphics pipeline diagnostics patch.
  return []<typename Pipeline>(const Pipeline& native) {
    if constexpr (requires { native.creationResult; }) {
      return std::format("CreateGraphicsPipelineState HRESULT {:#010x}",
                         static_cast<uint32_t>(native.creationResult));
    }
    return std::string("CreateGraphicsPipelineState HRESULT unavailable in this Plume revision");
  }(static_cast<const plume::D3D12GraphicsPipeline&>(pipeline));
}

bool IsNullBacked(const plume::RenderPipeline* graphics_pipeline) {
  return !graphics_pipeline ||
         static_cast<const plume::D3D12GraphicsPipeline*>(graphics_pipeline)->d3d == nullptr;
}

bool IsNullBackedCompute(const plume::RenderPipeline* compute_pipeline) {
  return !compute_pipeline ||
         static_cast<const plume::D3D12ComputePipeline*>(compute_pipeline)->d3d == nullptr;
}

bool IsNullBacked(const plume::RenderPipelineLayout* layout) {
  return !layout ||
         static_cast<const plume::D3D12PipelineLayout*>(layout)->rootSignature == nullptr;
}

bool IsNullBacked(const plume::RenderShader* shader) {
  // D3D12 keeps the bytecode; nothing is compiled until a pipeline uses it.
  return !shader || static_cast<const plume::D3D12Shader*>(shader)->d3d.empty();
}

bool IsNullBacked(const plume::RenderSampler* sampler) {
  return !sampler;
}

bool IsNullBacked(const plume::RenderQueryPool* pool) {
  if (!pool) {
    return true;
  }
  const auto* p = static_cast<const plume::D3D12QueryPool*>(pool);
  return p->d3d == nullptr || IsNullBacked(p->readbackBuffer.get());
}

QueryReadback ReadQueryResults(plume::RenderQueryPool& pool) {
  auto& native = static_cast<plume::D3D12QueryPool&>(pool);
  auto* buffer = static_cast<plume::D3D12Buffer*>(native.readbackBuffer.get());
  if (!buffer || !buffer->d3d || !native.device || native.results.empty()) {
    return {nullptr, static_cast<uint32_t>(E_POINTER)};
  }
  // Plume's queryResults copies unconditionally from Map, whose pointer can be null.
  // CHECK: capture the native Map HRESULT and removal reason on the iGPU repro.
  const HRESULT hr = ReadQueryBytes(*buffer->d3d, native.results);
  if (FAILED(hr)) {
    return {nullptr, static_cast<uint32_t>(hr)};
  }
  if (native.type == plume::RenderQueryType::TIMESTAMP) {
    for (uint64_t& result : native.results) {
      result = uint64_t(double(result) / double(native.device->timestampFrequency) * 1e9);
    }
  }
  return {native.results.data()};
}

bool IsNullBacked(const plume::RenderCommandQueue* queue) {
  return !queue || static_cast<const plume::D3D12CommandQueue*>(queue)->d3d == nullptr;
}

bool IsNullBacked(const plume::RenderFramebuffer* framebuffer) {
  // A D3D12 framebuffer is its RTV/DSV descriptors: failed if any of them
  // could not be allocated.
  if (!framebuffer) {
    return true;
  }
  const auto* f = static_cast<const plume::D3D12Framebuffer*>(framebuffer);
  for (uint32_t offset : f->colorTargetAllocatorOffsets) {
    if (offset == plume::D3D12DescriptorHeapAllocator::INVALID_OFFSET) {
      return true;
    }
  }
  return f->depthTarget != nullptr &&
         f->depthTargetAllocatorOffset == plume::D3D12DescriptorHeapAllocator::INVALID_OFFSET;
}

bool DescriptorSetAllocated(const plume::RenderDescriptorSet* set, uint32_t view_count,
                            uint32_t sampler_count) {
  if (!set) {
    return false;
  }
  const auto* s = static_cast<const plume::D3D12DescriptorSet*>(set);
  return s->viewAllocation.count == view_count && s->samplerAllocation.count == sampler_count;
}

bool TimestampsSupported(plume::RenderDevice* device) {
  const auto* dev = static_cast<const plume::D3D12Device*>(device);
  return dev && dev->timestampFrequency > 1;
}

std::string RequirementProblem(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return {};
  }
  // A query that fails says nothing (a driver that cannot answer is not turned away for it); only
  // an answer below the line does.
  std::string problem;
  // Every host shader and every guest shader is DXIL, which a driver takes from shader model 6.0.
  // Asked for 6.0, a driver that stops at 5.1 answers with 5.1.
  D3D12_FEATURE_DATA_SHADER_MODEL model = {};
  model.HighestShaderModel = D3D_SHADER_MODEL_6_0;
  if (SUCCEEDED(dev->d3d->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) &&
      model.HighestShaderModel < D3D_SHADER_MODEL_6_0) {
    const uint32_t found = static_cast<uint32_t>(model.HighestShaderModel);
    problem = std::format("it offers shader model {}.{} and the shaders need 6.0 (an older graphics "
                          "card or driver)",
                          found >> 4, found & 0xF);
  }
  // The textures of the whole renderer are one unbounded range of 32,768 views in a descriptor
  // table (descriptors.h); resource binding tier 1 allows 128 shader resource views in all the
  // tables of a stage, so the root signature cannot be made.
  D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
  if (SUCCEEDED(dev->d3d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options,
                                              sizeof(options))) &&
      options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_2) {
    problem += std::format("{}its resource binding tier is {} and the renderer needs 2 (an older "
                           "graphics card)",
                           problem.empty() ? "" : "; ", static_cast<int>(options.ResourceBindingTier));
  }
  return problem;
}

std::string DescribeCapabilities(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return {};
  }
  // The highest shader model the driver takes: asked from the newest number this build can name (6.9)
  // down, as a driver answers E_INVALIDARG for a model newer than it knows.
  uint32_t shader_model = 0;
  for (uint32_t model = 0x69; model >= 0x60 && shader_model == 0; --model) {
    D3D12_FEATURE_DATA_SHADER_MODEL data = {};
    data.HighestShaderModel = static_cast<D3D_SHADER_MODEL>(model);
    if (SUCCEEDED(dev->d3d->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &data, sizeof(data)))) {
      shader_model = static_cast<uint32_t>(data.HighestShaderModel);
    }
  }
  const auto answer = [](bool known, bool value) { return known ? (value ? "yes" : "no") : "?"; };
  D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
  const bool have_options = SUCCEEDED(
      dev->d3d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)));
  D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {};
  const bool have_options1 = SUCCEEDED(
      dev->d3d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1)));
  D3D12_FEATURE_DATA_D3D12_OPTIONS4 options4 = {};
  const bool have_options4 = SUCCEEDED(
      dev->d3d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS4, &options4, sizeof(options4)));
  std::string tier = "?";
  if (have_options) {
    tier = std::to_string(static_cast<int>(options.ResourceBindingTier));
  }
  return std::format(
      "D3D12 shader model {}.{}, resource binding tier {}, wave operations {}, 16-bit shader "
      "operations {}, rasterizer ordered views {}, typed UAV loads of more formats {}",
      shader_model >> 4, shader_model & 0xF, tier, answer(have_options1, options1.WaveOps),
      answer(have_options4, options4.Native16BitShaderOpsSupported),
      answer(have_options, options.ROVsSupported),
      answer(have_options, options.TypedUAVLoadAdditionalFormats));
}

AdapterIds QueryAdapterIds(plume::RenderDevice* device) {
  AdapterIds out;
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->adapter) {
    return out;
  }
  IDXGIAdapter1* adapter = nullptr;
  if (FAILED(dev->adapter->QueryInterface(IID_PPV_ARGS(&adapter))) || !adapter) {
    return out;
  }
  DXGI_ADAPTER_DESC1 desc{};
  if (SUCCEEDED(adapter->GetDesc1(&desc))) {
    out.vendor_id = desc.VendorId;
    out.device_id = desc.DeviceId;
    out.revision = desc.Revision;
  }
  adapter->Release();
  return out;
}

std::string DescribeDevice(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return "D3D12";
  }
  static const D3D_FEATURE_LEVEL kLevels[] = {D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1,
                                              D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1,
                                              D3D_FEATURE_LEVEL_11_0};
  D3D12_FEATURE_DATA_FEATURE_LEVELS levels = {};
  levels.NumFeatureLevels = static_cast<UINT>(std::size(kLevels));
  levels.pFeatureLevelsRequested = kLevels;
  if (FAILED(dev->d3d->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &levels,
                                           sizeof(levels)))) {
    return "D3D12";
  }
  const uint32_t fl = static_cast<uint32_t>(levels.MaxSupportedFeatureLevel);
  return std::format("D3D12 {}_{}", (fl >> 12) & 0xF, (fl >> 8) & 0xF);
}

namespace {

// IDXGIAdapter3 of the device's adapter, or null; the caller releases it.
IDXGIAdapter3* AdapterOf(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->adapter) {
    return nullptr;
  }
  IDXGIAdapter3* adapter = nullptr;
  if (FAILED(dev->adapter->QueryInterface(IID_PPV_ARGS(&adapter))) || !adapter) {
    return nullptr;
  }
  return adapter;
}

// Whether the adapter shares memory with the CPU: Plume's UMA flag (D3D12_FEATURE_ARCHITECTURE1's
// UMA; D3D12 never fills the device type).
bool SharesMemory(plume::RenderDevice* device) {
  return uma_budget::IsSharedMemory(device->getCapabilities().uma, false, false);
}

uma_budget::Result BudgetOf(plume::RenderDevice* device, const DXGI_QUERY_VIDEO_MEMORY_INFO& local) {
  if (!SharesMemory(device)) {
    uma_budget::Result result;
    result.used = local.CurrentUsage;
    result.budget = local.Budget;
    result.raw_budget = local.Budget;
    result.heaps = local.Budget != 0 ? 1 : 0;
    result.rule = local.Budget != 0 ? uma_budget::Rule::kBiggestHeap : uma_budget::Rule::kNone;
    return result;
  }
  return uma_budget::Segment(local.CurrentUsage, local.Budget, uma_budget::SystemMemoryBytes());
}

}  // namespace

namespace {

struct PlacedTarget final : plume::D3D12Texture {
  std::shared_ptr<D3D12MA::Allocation> heap;
  ~PlacedTarget() override {
    if (d3d) {
      d3d->Release();
      d3d = nullptr;
    }
  }
};

D3D12_RESOURCE_DESC TargetDesc(const plume::RenderTextureDesc& desc) {
  D3D12_RESOURCE_DESC target{};
  target.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  target.Width = desc.width;
  target.Height = desc.height;
  target.DepthOrArraySize = 1;
  target.MipLevels = 1;
  target.Format = desc.format == plume::RenderFormat::R16_FLOAT
                      ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
  target.SampleDesc.Count = 1;
  target.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  return target;
}

}  // namespace

AliasedTargets CreateAliasedTargets(plume::RenderDevice* device,
                                    const plume::RenderTextureDesc& first,
                                    const plume::RenderTextureDesc& second) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d || !dev->allocator) {
    return {};
  }
  const auto a = TargetDesc(first);
  const auto b = TargetDesc(second);
  const auto info_a = dev->d3d->GetResourceAllocationInfo(0, 1, &a);
  const auto info_b = dev->d3d->GetResourceAllocationInfo(0, 1, &b);
  const D3D12_RESOURCE_ALLOCATION_INFO info{std::max(info_a.SizeInBytes, info_b.SizeInBytes),
                                            std::max(info_a.Alignment, info_b.Alignment)};
  if (info.SizeInBytes == UINT64_MAX || info.Alignment == 0) {
    return {};
  }
  D3D12MA::ALLOCATION_DESC request{};
  request.HeapType = D3D12_HEAP_TYPE_DEFAULT;
  request.ExtraHeapFlags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
  D3D12MA::Allocation* allocation = nullptr;
  if (FAILED(dev->allocator->AllocateMemory(&request, &info, &allocation)) || !allocation) {
    return {};
  }
  const std::shared_ptr<D3D12MA::Allocation> heap(allocation, [](auto* p) { p->Release(); });
  const auto make = [&](const auto& native, const auto& desc) -> std::unique_ptr<plume::RenderTexture> {
    auto image = std::make_unique<PlacedTarget>();
    image->heap = heap;
    image->device = dev;
    image->desc = desc;
    if (FAILED(dev->allocator->CreateAliasingResource(allocation, 0, &native, D3D12_RESOURCE_STATE_COMMON,
                                                       nullptr, IID_PPV_ARGS(&image->d3d)))) {
      return nullptr;
    }
    return image;
  };
  auto x = make(a, first);
  auto y = x ? make(b, second) : nullptr;
  if (!x || !y) {
    return {};
  }
  return {std::move(x), std::move(y), info.SizeInBytes};
}

void ActivateAliasedTarget(plume::RenderCommandList* list, plume::RenderTexture* texture) {
  auto* commands = static_cast<plume::D3D12CommandList*>(list);
  auto* image = static_cast<plume::D3D12Texture*>(texture);
  if (!commands || !commands->d3d || !image || !image->d3d) {
    return;
  }
  // CHECK: D3D12 debug layer on both handoffs, including a frame split between them.
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
  barrier.Aliasing.pResourceAfter = image->d3d;
  commands->d3d->ResourceBarrier(1, &barrier);
}

bool SupportsPackedColourTarget(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R11G11B10_FLOAT};
  constexpr auto required = D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE |
                            D3D12_FORMAT_SUPPORT1_SHADER_LOAD;
  return dev && dev->d3d &&
         SUCCEEDED(dev->d3d->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
         (support.Support1 & required) == required;
}

VideoMemory QueryVideoMemory(plume::RenderDevice* device) {
  // The LOCAL segment group is the budget of a card with its own memory. On an adapter that shares
  // memory with the CPU Microsoft's residency page says UMA adapters have one pool, and LOCAL is that
  // pool (measured on the 2-CU iGPU: 15648 MiB, the shared memory, not the 485 MiB carve-out), so the
  // reading is the same segment, held to a share of the RAM and floored (uma_budget.h).
  VideoMemory out;
  IDXGIAdapter3* adapter = AdapterOf(device);
  if (!adapter) {
    return out;
  }
  DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
  if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
    const uma_budget::Result result = BudgetOf(device, info);
    out.used = result.used;
    out.budget = result.budget;
  }
  adapter->Release();
  return out;
}

std::string DescribeVideoMemory(plume::RenderDevice* device) {
  IDXGIAdapter3* adapter = AdapterOf(device);
  if (!adapter) {
    return uma_budget::Describe(uma_budget::Result{}, nullptr, 0, 0);
  }
  DXGI_QUERY_VIDEO_MEMORY_INFO local = {}, non_local = {};
  const bool have_local =
      SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local));
  const bool have_non_local =
      SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &non_local));
  DXGI_ADAPTER_DESC desc = {};
  const bool have_desc = SUCCEEDED(adapter->GetDesc(&desc));
  adapter->Release();
  // What DXGI says about the other pool and the adapter's own figures, so a report from other hardware
  // shows whether LOCAL was the whole shared memory there too.
  const auto mib = [](uint64_t bytes) { return std::to_string(bytes / uma_budget::kMiB); };
  std::string segments = std::string("NON_LOCAL budget ") +
                         (have_non_local ? mib(non_local.Budget) : std::string("?")) + " MiB";
  if (have_desc) {
    segments += ", DXGI dedicated " + mib(desc.DedicatedVideoMemory) + " MiB, shared system " +
                mib(desc.SharedSystemMemory) + " MiB";
  }
  if (!have_local) {
    return uma_budget::Describe(uma_budget::Result{}, nullptr, 0, 0) + " (" + segments + ")";
  }
  const uma_budget::Result result = BudgetOf(device, local);
  if (result.rule == uma_budget::Rule::kBiggestHeap) {
    return "video memory budget: the adapter has its own memory: the LOCAL segment, " +
           mib(result.budget) + " MiB (" + segments + ")";
  }
  return uma_budget::Describe(result, nullptr, 0, uma_budget::SystemMemoryBytes(), segments);
}

void* CreateLossProbe(plume::RenderDevice*) {
  return nullptr;  // GetDeviceRemovedReason needs no object
}

void DestroyLossProbe(plume::RenderDevice*, void*) {}

bool StopBackgroundWork(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return false;
  }
  const HRESULT hr = dev->d3d->SetBackgroundProcessingMode(
      D3D12_BACKGROUND_PROCESSING_MODE_DISABLE_BACKGROUND_WORK,
      D3D12_MEASUREMENTS_ACTION_DISCARD_PREVIOUS, nullptr, nullptr);
  if (FAILED(hr)) {
    REXLOG_WARN("[gpu] could not refuse the driver's background work (SetBackgroundProcessingMode HRESULT {:#010x})",
                static_cast<uint32_t>(hr));
  }
  return SUCCEEDED(hr);
}

int64_t DeviceRemovedReason(plume::RenderDevice* device, void*) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return 0;
  }
  const HRESULT reason = dev->d3d->GetDeviceRemovedReason();
  return FAILED(reason) ? static_cast<int64_t>(static_cast<uint32_t>(reason)) : 0;
}

bool ConfigureDred() {
  using Microsoft::WRL::ComPtr;
  ComPtr<ID3D12DeviceRemovedExtendedDataSettings1> contexts;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&contexts))) && contexts) {
    contexts->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    contexts->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    contexts->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    return true;
  }
  ComPtr<ID3D12DeviceRemovedExtendedDataSettings> settings;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&settings))) && settings) {
    settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    REXLOG_WARN("[gpu] DRED breadcrumb contexts are unavailable on this runtime");
    return true;
  }
  REXLOG_WARN("[gpu] DRED settings are unavailable on this runtime");
  return false;
}

void NameCrashQueue(plume::RenderCommandQueue* queue) {
  auto* commands = static_cast<plume::D3D12CommandQueue*>(queue);
  if (commands && commands->d3d) {
    commands->d3d->SetName(L"LARecomp graphics queue");
  }
}

void NameCrashList(plume::RenderCommandList* list, uint32_t slot, uint32_t batch) {
  auto* commands = static_cast<plume::D3D12CommandList*>(list);
  if (commands && commands->d3d) {
    commands->d3d->SetName(std::format(L"LARecomp frame slot {} list {}", slot, batch).c_str());
  }
}

void RecordCrashPass(plume::RenderCommandList* list, std::string_view label) {
  auto* commands = static_cast<plume::D3D12CommandList*>(list);
  if (!commands || !commands->d3d) {
    return;
  }
  // Same UTF-16 PIX encoding as Plume's BeginEvent. A point marker makes the
  // pass boundary self-contained when a logical frame uses multiple lists.
  std::wstring text(device_fault::kDredPassPrefix.begin(), device_fault::kDredPassPrefix.end());
  text.append(label.begin(), label.end());
  commands->d3d->SetMarker(0, text.c_str(), UINT((text.size() + 1) * sizeof(wchar_t)));
}

bool ForceDeviceRemoval(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  Microsoft::WRL::ComPtr<ID3D12Device5> removable;
  if (!dev || !dev->d3d || FAILED(dev->d3d->QueryInterface(IID_PPV_ARGS(&removable))) ||
      !removable) {
    return false;
  }
  removable->RemoveDevice();
  return true;
}

namespace {

std::string DredName(const wchar_t* wide, const char* narrow = nullptr) {
  if (!wide || !*wide) {
    return narrow ? std::string(narrow) : std::string();
  }
  std::string result;
  for (const wchar_t character : std::wstring_view(wide)) {
    result.push_back(character < 0x80 ? static_cast<char>(character) : '?');
  }
  return result;
}

std::string DredOperation(D3D12_AUTO_BREADCRUMB_OP op) {
  switch (op) {
    case D3D12_AUTO_BREADCRUMB_OP_SETMARKER: return "SetMarker";
    case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT: return "BeginEvent";
    case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT: return "EndEvent";
    case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED: return "DrawInstanced";
    case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED: return "DrawIndexedInstanced";
    case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT: return "ExecuteIndirect";
    case D3D12_AUTO_BREADCRUMB_OP_DISPATCH: return "Dispatch";
    case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION: return "CopyBufferRegion";
    case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION: return "CopyTextureRegion";
    case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE: return "CopyResource";
    case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE: return "ResolveSubresource";
    case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCEREGION: return "ResolveSubresourceRegion";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW: return "ClearRenderTargetView";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW: return "ClearUnorderedAccessView";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW: return "ClearDepthStencilView";
    case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER: return "ResourceBarrier";
    case D3D12_AUTO_BREADCRUMB_OP_PRESENT: return "Present";
    case D3D12_AUTO_BREADCRUMB_OP_RESOLVEQUERYDATA: return "ResolveQueryData";
    case D3D12_AUTO_BREADCRUMB_OP_BEGINSUBMISSION: return "BeginSubmission";
    case D3D12_AUTO_BREADCRUMB_OP_ENDSUBMISSION: return "EndSubmission";
    case D3D12_AUTO_BREADCRUMB_OP_WRITEBUFFERIMMEDIATE: return "WriteBufferImmediate";
    case D3D12_AUTO_BREADCRUMB_OP_BUILDRAYTRACINGACCELERATIONSTRUCTURE:
      return "BuildRaytracingAccelerationStructure";
    case D3D12_AUTO_BREADCRUMB_OP_DISPATCHRAYS: return "DispatchRays";
    default: return std::format("DRED op {}", static_cast<uint32_t>(op));
  }
}

std::string DredAllocationKind(D3D12_DRED_ALLOCATION_TYPE type) {
  switch (type) {
    case D3D12_DRED_ALLOCATION_TYPE_RESOURCE: return "resource";
    case D3D12_DRED_ALLOCATION_TYPE_HEAP: return "heap";
    case D3D12_DRED_ALLOCATION_TYPE_DESCRIPTOR_HEAP: return "descriptor heap";
    case D3D12_DRED_ALLOCATION_TYPE_QUERY_HEAP: return "query heap";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_QUEUE: return "command queue";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_LIST: return "command list";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_ALLOCATOR: return "command allocator";
    case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_STATE: return "pipeline state";
    case D3D12_DRED_ALLOCATION_TYPE_STATE_OBJECT: return "state object";
    default: return std::format("DRED type {}", static_cast<uint32_t>(type));
  }
}

template <typename Node>
void ReadBreadcrumbs(std::vector<std::string>& lines, const Node* node,
                     std::string_view target = {}, const std::vector<std::string>& labels = {}) {
  constexpr size_t kMaxLists = 32;
  for (size_t i = 0; node && i < kMaxLists; ++i, node = node->pNext) {
    device_fault::DredBreadcrumbs report;
    report.queue = DredName(node->pCommandQueueDebugNameW, node->pCommandQueueDebugNameA);
    report.list = DredName(node->pCommandListDebugNameW, node->pCommandListDebugNameA);
    if (!target.empty() && report.list != target) continue;
    report.operation_count = node->BreadcrumbCount;
    if (node->pLastBreadcrumbValue) {
      const uint32_t completed = *node->pLastBreadcrumbValue;
      report.completed = completed;
      if (node->pCommandHistory) {
        const auto indices = device_fault::DredHistoryIndices(report.operation_count, completed);
        if (indices.last_completed) {
          report.last_completed_operation =
              DredOperation(node->pCommandHistory[*indices.last_completed]);
        }
        if (indices.first_unfinished) {
          report.first_unfinished_operation =
              DredOperation(node->pCommandHistory[*indices.first_unfinished]);
        }
      }
      if constexpr (requires { node->pBreadcrumbContexts; }) {
        if (node->pBreadcrumbContexts) {
          for (UINT j = 0; j < node->BreadcrumbContextsCount; ++j) {
            const auto& context = node->pBreadcrumbContexts[j];
            if (context.BreadcrumbIndex > completed) continue;
            const std::string text = DredName(context.pContextString);
            const std::string_view label = device_fault::DredPassLabel(text);
            if (!label.empty()) {
              report.markers.push_back({context.BreadcrumbIndex, std::string(label)});
            }
          }
        }
      }
    }
    if (!target.empty()) {
      if (!report.markers.empty() || !node->pCommandHistory || !report.completed ||
          *report.completed == 0 || *report.completed >= report.operation_count) continue;
      const auto is_marker = [&](uint32_t index) {
        return node->pCommandHistory[index] == D3D12_AUTO_BREADCRUMB_OP_SETMARKER;
      };
      if (device_fault::RecoverDredPasses(report, labels, is_marker)) {
        lines.push_back(device_fault::DescribeBreadcrumbs(report) + " (from recorded pass order)");
      } else {
        const auto count = std::min(report.operation_count, 65536u);
        const auto markers = std::count(node->pCommandHistory, node->pCommandHistory + count,
                                        D3D12_AUTO_BREADCRUMB_OP_SETMARKER);
        lines.push_back(std::format("DRED '{}': cannot match {} retained markers to {} recorded passes",
                                    target, markers, labels.size()));
      }
      return;
    }
    std::string line = device_fault::DescribeBreadcrumbs(report);
    if constexpr (requires { node->BreadcrumbContextsCount; }) {
      if (report.markers.empty() && report.completed && *report.completed < report.operation_count) {
        line += std::format("; {} DRED contexts on list", node->BreadcrumbContextsCount);
      }
    }
    lines.push_back(std::move(line));
  }
  if (node && target.empty()) {
    lines.emplace_back("DRED breadcrumbs: more command lists omitted");
  }
}

template <typename Output>
void ReadPageFault(std::vector<std::string>& lines, const Output& fault) {
  // CHECK: a hardware-reported page fault resolves to the named allocation in the report.
  std::vector<device_fault::DredAllocation> allocations;
  constexpr size_t kMaxAllocations = 32;
  bool truncated = false;
  const auto read = [&](auto* node, bool freed) {
    for (size_t i = 0; node && i < kMaxAllocations; ++i, node = node->pNext) {
      allocations.push_back({DredName(node->ObjectNameW, node->ObjectNameA),
                             DredAllocationKind(node->AllocationType), freed});
    }
    truncated |= node != nullptr;
  };
  if (fault.PageFaultVA) {
    read(fault.pHeadExistingAllocationNode, false);
    read(fault.pHeadRecentFreedAllocationNode, true);
  }
  for (std::string& line : device_fault::DescribePageFault(fault.PageFaultVA, allocations)) {
    lines.push_back(std::move(line));
  }
  if (truncated) {
    lines.emplace_back("  DRED omitted more matching allocations");
  }
}

template <typename Crumbs, typename Fault, typename ReadCrumbs, typename ReadFault>
std::vector<std::string> ReadDred(ReadCrumbs get_crumbs, ReadFault get_fault) {
  std::vector<std::string> lines;
  Crumbs crumbs{};
  const HRESULT breadcrumbs = get_crumbs(&crumbs);
  if (SUCCEEDED(breadcrumbs) && crumbs.pHeadAutoBreadcrumbNode) {
    lines.emplace_back("DRED GPU progress is approximate");
    ReadBreadcrumbs(lines, crumbs.pHeadAutoBreadcrumbNode);
  } else {
    lines.push_back(std::format("DRED breadcrumbs: no command lists reported ({:#010x})",
                                static_cast<uint32_t>(breadcrumbs)));
  }
  Fault fault{};
  const HRESULT page_fault = get_fault(&fault);
  if (SUCCEEDED(page_fault)) {
    ReadPageFault(lines, fault);
  } else {
    lines.push_back(std::format("DRED page fault data unavailable ({:#010x})",
                                static_cast<uint32_t>(page_fault)));
  }
  return lines;
}

}  // namespace

void AppendDredPasses(plume::RenderDevice* device, uint32_t slot, const std::vector<std::string>& labels,
                      std::vector<std::string>& lines) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) return;
  const auto target = std::format("LARecomp frame slot {} list 0", slot);
  Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData1> dred;
  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 crumbs{};
  if (SUCCEEDED(dev->d3d->QueryInterface(IID_PPV_ARGS(&dred))) &&
      SUCCEEDED(dred->GetAutoBreadcrumbsOutput1(&crumbs))) {
    ReadBreadcrumbs(lines, crumbs.pHeadAutoBreadcrumbNode, target, labels);
    return;
  }
  Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData> legacy;
  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT old{};
  if (SUCCEEDED(dev->d3d->QueryInterface(IID_PPV_ARGS(&legacy))) &&
      SUCCEEDED(legacy->GetAutoBreadcrumbsOutput(&old))) {
    ReadBreadcrumbs(lines, old.pHeadAutoBreadcrumbNode, target, labels);
  }
}

std::vector<std::string> DescribeDeviceFault(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return {};
  }
  using Microsoft::WRL::ComPtr;
  ComPtr<ID3D12DeviceRemovedExtendedData1> dred1;
  if (SUCCEEDED(dev->d3d->QueryInterface(IID_PPV_ARGS(&dred1))) && dred1) {
    return ReadDred<D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1, D3D12_DRED_PAGE_FAULT_OUTPUT1>(
        [&](auto* out) { return dred1->GetAutoBreadcrumbsOutput1(out); },
        [&](auto* out) { return dred1->GetPageFaultAllocationOutput1(out); });
  }
  ComPtr<ID3D12DeviceRemovedExtendedData> dred;
  if (SUCCEEDED(dev->d3d->QueryInterface(IID_PPV_ARGS(&dred))) && dred) {
    return ReadDred<D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT, D3D12_DRED_PAGE_FAULT_OUTPUT>(
        [&](auto* out) { return dred->GetAutoBreadcrumbsOutput(out); },
        [&](auto* out) { return dred->GetPageFaultAllocationOutput(out); });
  }
  return {"DRED report interface is unavailable"};
}

std::string DescribeLossReporting(plume::RenderDevice*, void*, bool diagnostics) {
  return diagnostics ? "a loss is read from GetDeviceRemovedReason; DRED is on"
                     : "a loss is read from GetDeviceRemovedReason; DRED is off";
}

bool QueryPresentStatistics(plume::RenderSwapChain* swap_chain, PresentStatistics& out) {
  auto* chain = static_cast<plume::D3D12SwapChain*>(swap_chain);
  if (!chain || !chain->d3d) {
    return false;
  }
  UINT count = 0;
  if (FAILED(chain->d3d->GetLastPresentCount(&count))) {
    return false;
  }
  out.present_count = count;
  DXGI_FRAME_STATISTICS stats = {};
  out.statistics = SUCCEEDED(chain->d3d->GetFrameStatistics(&stats));
  if (out.statistics) {
    out.on_screen_present = stats.PresentCount;
    out.present_refresh = stats.PresentRefreshCount;
    out.sync_refresh = stats.SyncRefreshCount;
    out.sync_qpc = stats.SyncQPCTime.QuadPart;
  }
  return true;
}

bool NeedsSwapChainResize(const plume::RenderSwapChain& swap_chain, bool needs_recovery) {
  const auto& chain = static_cast<const plume::D3D12SwapChain&>(swap_chain);
  const SwapChainState current{chain.getWidth(), chain.getHeight(),
                               static_cast<uint32_t>(chain.nativeFormat),
                               static_cast<uint32_t>(chain.getColorSpace()), chain.getTextureCount(),
                               chain.isVsyncEnabled(), chain.swapChainFlags};
  // ResizeBuffers retains the format, color space, buffer count and creation flags. DXGI
  // applies vsync on the Present call, so the live setting already applies to both states.
  SwapChainState requested = current;
  RECT client{};
  const HWND hwnd = chain.getWindow();
  if (hwnd && GetClientRect(hwnd, &client)) {
    requested.width = static_cast<uint32_t>(client.right - client.left);
    requested.height = static_cast<uint32_t>(client.bottom - client.top);
  }
  return ShouldRebuildSwapChain(current, requested, needs_recovery);
}

PresentResult PresentNowait(plume::RenderSwapChain* swap_chain) {
  auto* chain = static_cast<plume::D3D12SwapChain*>(swap_chain);
  if (!chain || !chain->d3d) {
    return PresentResult::kFailed;
  }
#if defined(LARECOMP_HAS_DLSS) && defined(LARECOMP_PLUME_D3D12_PRESENT_HOOK)
  IDXGISwapChain1* current = chain->d3d;
  UpgradeSwapChainAtPresent(nullptr, &current);
  chain->d3d = static_cast<IDXGISwapChain3*>(current);
#endif
  // Match the pinned Plume's D3D12SwapChain::present sync interval and tearing flags.
  const UINT interval = (chain->vsyncEnabled && !chain->desc.enablePresentWait) ? 1 : 0;
  const bool tearing = !chain->vsyncEnabled &&
                       (chain->swapChainFlags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0;
  const UINT flags = DXGI_PRESENT_DO_NOT_WAIT | (tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
  static_assert(kDxgiWasStillDrawing == DXGI_ERROR_WAS_STILL_DRAWING);
  const ScopedGpuWaitDetail detail(GpuWaitKind::kPresentCall);
  return ClassifyDxgiPresentNowait(chain->d3d->Present(interval, flags));
}

namespace {

// The entry of Windows' graphics settings for this exe: the value named by the exe's full path in
// HKCU, Software, Microsoft, DirectX, UserGpuPreferences, with data like "GpuPreference=2;".
// 0 = let Windows decide, 1 = power saving, 2 = high performance, -1 = no entry.
int WindowsGpuPreference() {
  wchar_t exe[MAX_PATH];
  const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return -1;
  }
  wchar_t data[128];
  DWORD size = sizeof(data);
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", exe,
                   RRF_RT_REG_SZ, nullptr, data, &size) != ERROR_SUCCESS) {
    return -1;
  }
  constexpr wchar_t kItem[] = L"GpuPreference=";
  const wchar_t* item = wcsstr(data, kItem);
  const wchar_t digit = item ? item[std::size(kItem) - 1] : L'\0';
  return digit >= L'0' && digit <= L'2' ? digit - L'0' : -1;
}

// DefaultAdapterName's choice. `log` is off for a caller that only needs the name.
std::string PickDefaultAdapter(bool log) {
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory1;
  Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory1))) || FAILED(factory1.As(&factory))) {
    if (log) {
      REXLOG_INFO("[gpu] D3D12 adapter: no IDXGIFactory6 (Windows before 10 1803); Plume picks "
                  "the adapter with the most video memory");
    }
    return {};
  }
  const int preference = WindowsGpuPreference();
  const DXGI_GPU_PREFERENCE order = preference == 1 ? DXGI_GPU_PREFERENCE_MINIMUM_POWER
                                                    : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
  // Windows' order, without the adapters Plume skips too (software, remote, no D3D12 at 11_0).
  std::vector<std::string> names;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; SUCCEEDED(factory->EnumAdapterByGpuPreference(i, order, IID_PPV_ARGS(&adapter)));
       ++i, adapter.Reset()) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) ||
        (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE)) ||
        FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                                 nullptr))) {
      continue;
    }
    char name[512];  // the same UTF-8 name Plume compares with
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name),
                                          nullptr, nullptr);
    names.emplace_back(name, bytes > 0 ? bytes - 1 : 0);
  }
  if (names.empty()) {
    if (log) {
      REXLOG_INFO("[gpu] D3D12 adapter: none listed by IDXGIFactory6; Plume picks");
    }
    return {};
  }
  if (std::count(names.begin(), names.end(), names.front()) > 1) {
    if (log) {
      REXLOG_INFO("[gpu] D3D12 adapter: '{}' comes first but {} adapters have that name, which "
                  "Plume cannot tell apart; Plume picks", names.front(),
                  std::count(names.begin(), names.end(), names.front()));
    }
    return {};
  }
  const char* why = preference == 1   ? "Windows' graphics setting for this app: power saving"
                    : preference == 2 ? "Windows' graphics setting for this app: high performance"
                    : preference == 0 ? "Windows' graphics setting for this app: let Windows "
                                        "decide; the high-performance GPU"
                                      : "no graphics setting for this app; the high-performance GPU";
  if (log) {
    REXLOG_INFO("[gpu] D3D12 adapter '{}': {} (mcla_gpu_adapter empty)", names.front(), why);
  }
  return names.front();
}

}  // namespace

std::string DefaultAdapterName() {
  return PickDefaultAdapter(true);
}

RenderingAdapter DescribeRenderingAdapter(const std::string& preferred_adapter) {
  RenderingAdapter out;
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    return out;
  }
  // The name Device::Open will ask Plume for. Empty is fine: Plume then picks by video memory.
  const std::string wanted = preferred_adapter.empty() ? PickDefaultAdapter(false)
                                                       : preferred_adapter;
  // What Plume's D3D12Device does with that name (plume_d3d12.cpp, Plume pin 251248e): the first
  // adapter of that name wins at once; without one, the adapter with the most dedicated video
  // memory (the first of equals). Software, remote and no-D3D12 adapters are skipped there too.
  Microsoft::WRL::ComPtr<IDXGIAdapter1> chosen;
  uint64_t chosen_memory = 0;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()));
       ++i, adapter.Reset()) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) ||
        (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE)) ||
        FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                                 nullptr))) {
      continue;
    }
    char name[512];  // the same UTF-8 name Plume compares with
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name),
                                          nullptr, nullptr);
    const std::string utf8(name, bytes > 0 ? bytes - 1 : 0);
    const bool named = !wanted.empty() && utf8 == wanted;
    if (named || !chosen || desc.DedicatedVideoMemory > chosen_memory) {
      chosen = adapter;
      chosen_memory = desc.DedicatedVideoMemory;
      out.found = true;
      out.name = utf8;
      out.vendor_id = desc.VendorId;
      out.index = static_cast<int>(i);
      if (named) {
        break;
      }
    }
  }
  if (!out.found) {
    return out;
  }
  // Only DXGI saying there is no output 0 counts as "none"; any other answer keeps D3D12.
  Microsoft::WRL::ComPtr<IDXGIOutput> output;
  out.has_outputs = chosen->EnumOutputs(0, output.GetAddressOf()) != DXGI_ERROR_NOT_FOUND;
  return out;
}

NativeDevice NativeDeviceOf(plume::RenderDevice* device) {
  NativeDevice out;
  const auto* dev = static_cast<const plume::D3D12Device*>(device);
  if (dev) {
    out.device = dev->d3d;
    if (dev->d3d) {
      static_assert(sizeof(LUID) == sizeof(uint64_t));
      const LUID luid = dev->d3d->GetAdapterLuid();
      std::memcpy(&out.adapter_luid, &luid, sizeof(luid));
    }
  }
  return out;
}

namespace {

class D3D12IndirectCompute final : public IndirectCompute {
 public:
  plume::RenderBuffer* arguments() const override { return buffer.get(); }

  void Dispatch(plume::RenderCommandList& list) const override {
    auto* native = static_cast<plume::D3D12CommandList&>(list).d3d;
    const auto* args = static_cast<const plume::D3D12Buffer*>(buffer.get());
    if (!native || !args || !args->d3d || !signature) return;
    // Leave the resource in the UAV state tracked by Plume.
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {args->d3d, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT};
    native->ResourceBarrier(1, &barrier);
    native->ExecuteIndirect(signature.Get(), 1, args->d3d, 0, nullptr, 0);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    native->ResourceBarrier(1, &barrier);
  }

  Microsoft::WRL::ComPtr<ID3D12CommandSignature> signature;
  std::unique_ptr<plume::RenderBuffer> buffer;
};

}  // namespace

std::unique_ptr<IndirectCompute> CreateIndirectCompute(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) return nullptr;
  auto result = std::make_unique<D3D12IndirectCompute>();
  D3D12_INDIRECT_ARGUMENT_DESC argument{};
  argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
  D3D12_COMMAND_SIGNATURE_DESC description{};
  description.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
  description.NumArgumentDescs = 1;
  description.pArgumentDescs = &argument;
  if (FAILED(dev->d3d->CreateCommandSignature(&description, nullptr, IID_PPV_ARGS(result->signature.GetAddressOf())))) return nullptr;
  result->buffer = dev->createBuffer(plume::RenderBufferDesc::DefaultBuffer(description.ByteStride,
      plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS));
  if (IsNullBacked(result->buffer.get())) return nullptr;
  result->buffer->setName("ssr tile dispatch arguments");
  return result;
}

void* NativeListHandle(plume::RenderCommandList* list) {
  const auto* l = static_cast<const plume::D3D12CommandList*>(list);
  return l ? l->d3d : nullptr;
}

void* NativeTextureHandle(const plume::RenderTexture* texture) {
  const auto* t = static_cast<const plume::D3D12Texture*>(texture);
  return t ? t->d3d : nullptr;
}

NativeImage NativeImageOf(const plume::RenderTexture* texture, ImageUse use) {
  NativeImage out;
  const auto* t = static_cast<const plume::D3D12Texture*>(texture);
  if (!t || !t->d3d) {
    return out;
  }
  out.resource = t->d3d;
  // The states Plume leaves a texture in for these layouts (toTextureState): shader read at the
  // compute stage is NON_PIXEL_SHADER_RESOURCE, general with the storage flag UNORDERED_ACCESS.
  out.state = use == ImageUse::kStorage ? uint32_t(D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                                        : uint32_t(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  out.mip_levels = t->desc.mipLevels ? t->desc.mipLevels : 1;
  out.array_layers = t->desc.arraySize ? t->desc.arraySize : 1;
  out.complete = true;
  return out;
}

void ForgetImageContents(plume::RenderTexture* texture) {
  (void)texture;  // Streamline gives D3D12 back buffers back in the present state
}

void InvalidateAfterExternalWork(plume::RenderCommandList* list) {
  auto* l = static_cast<plume::D3D12CommandList*>(list);
  if (!l) {
    return;
  }
  // What a compute runtime changes on the list: the descriptor heaps (SetDescriptorHeaps drops the
  // root tables bound to the old ones), its own compute root signature and pipeline. Plume's
  // cached pointers go, so the next setGraphicsPipelineLayout / setPipeline sets them again, and
  // the topology is set again with the next draw. The stencil reference and the dynamic depth bias
  // are not touched by a dispatch, so their caches stay true (resetting the stencil reference to 0
  // would skip the next set when a pipeline wants 0 while the list still holds another value).
  l->notifyDescriptorHeapWasChangedExternally();
  l->activeComputePipelineLayout = nullptr;
  l->activeGraphicsPipelineLayout = nullptr;
  l->activeGraphicsPipeline = nullptr;
  l->activeTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
}

UpscalerSupport QueryUpscalerSupport(plume::RenderDevice* device) {
  UpscalerSupport out;
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    out.reason = "there is no Direct3D 12 device";
    return out;
  }
  // The highest shader model the runtime (the Agility SDK next to the exe) and the driver offer: a
  // runtime that does not know a model answers E_INVALIDARG, so ask downwards.
  uint32_t shader_model = 0;
  for (uint32_t candidate = 0x69; candidate >= 0x60; --candidate) {
    D3D12_FEATURE_DATA_SHADER_MODEL model = {};
    model.HighestShaderModel = D3D_SHADER_MODEL(candidate);
    if (SUCCEEDED(dev->d3d->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model)))) {
      shader_model = uint32_t(model.HighestShaderModel);
      break;
    }
  }
  out.detail = std::format("shader model {}.{}", shader_model >> 4, shader_model & 0xF);
  // CHECK: FidelityFX's Direct3D 12 upscaler asks for shader model 6.2 at least (its documentation:
  // 6.2, the wave size shaders 6.6 where the driver has them); the runtime's own creation is the
  // final word, and its refusal is handled like any failure (off for the session, one log line).
  constexpr uint32_t kMinimum = 0x62;
  if (shader_model < kMinimum) {
    out.reason = std::format("the graphics card or driver offers shader model {}.{} and FidelityFX "
                             "needs 6.2", shader_model >> 4, shader_model & 0xF);
    return out;
  }
  out.ok = true;
  return out;
}

WaveOps QueryWaveOps(plume::RenderDevice* device) {
  WaveOps out;
  auto* dev = static_cast<plume::D3D12Device*>(device);
  if (!dev || !dev->d3d) {
    return out;
  }
  // WaveOps is the one answer for the wave intrinsics of shader model 6.0 (basic, vote, ballot, reductions) in every stage; a query that fails says nothing.
  D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {};
  if (FAILED(dev->d3d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1)))) {
    return out;
  }
  out.known = true;
  out.basic = out.ballot = out.arithmetic = out.in_compute = options1.WaveOps != FALSE;
  return out;
}

}  // namespace mcla::gpu::backend::d3d12

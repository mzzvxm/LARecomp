// MCLA GPU renderer -- the active backend, and backend.h's calls forwarded to
// its half (backend_d3d12.cpp, backend_vulkan.cpp). See backend.h.

#include "backend.h"
#include "gpu.h"

#include <rex/logging/log_category.h>

#include "backend_impl.h"
#include "present_rules.h"
#include "vulkan_start_guard.h"

// The active backend's version of `call`. With one backend in the build there
// is nothing to choose.
#if defined(LARECOMP_GPU_HAS_D3D12) && defined(LARECOMP_GPU_HAS_VULKAN)
#define MCLA_GPU_ACTIVE(call) \
  (::mcla::gpu::ActiveBackend() == ::mcla::gpu::Backend::kD3D12 ? d3d12::call : vulkan::call)
#elif defined(LARECOMP_GPU_HAS_D3D12)
#define MCLA_GPU_ACTIVE(call) d3d12::call
#elif defined(LARECOMP_GPU_HAS_METAL)
#define MCLA_GPU_ACTIVE(call) metal::call
#else
#define MCLA_GPU_ACTIVE(call) vulkan::call
#endif

namespace mcla::gpu {

namespace {

#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12) && defined(LARECOMP_GPU_HAS_VULKAN)
constexpr uint32_t kVendorNvidia = 0x10DE;

const char* VendorName(uint32_t vendor_id) {
  switch (vendor_id) {
    case kVendorNvidia:
      return "NVIDIA";
    case 0x1002:
      return "AMD";
    case 0x8086:
      return "Intel";
    default:
      return "other";
  }
}
#endif

}  // namespace

void SelectBackend(Backend backend) {
  if (!BackendCompiled(backend)) {
    REXLOG_ERROR("[gpu] {} is not in this build; {} stays selected", BackendName(backend),
                 BackendName());
    return;
  }
  detail::g_active_backend = backend;
}

const char* BackendName(Backend backend) {
  return backend == Backend::kD3D12 ? "D3D12" : backend == Backend::kVulkan ? "Vulkan" : "Metal";
}

const char* ActiveBackendFact() {
  return ActiveBackend() == Backend::kD3D12 ? "d3d12" : ActiveBackend() == Backend::kVulkan ? "vulkan" : "metal";
}

bool ParseBackend(std::string_view text, Backend& out) {
  out = kDefaultBackend;
  if (text == "auto") {
    return true;
  }
  if (text == "d3d12") {
    out = Backend::kD3D12;
    return true;
  }
  if (text == "vulkan") {
    out = Backend::kVulkan;
    return true;
  }
  return false;
}

Backend ChooseAutoBackend(const std::string& preferred_adapter, std::string& adapter) {
  adapter.clear();
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12) && defined(LARECOMP_GPU_HAS_VULKAN)
  // Why Vulkan here and D3D12 everywhere else: on a desktop where the GPU that renders is not
  // the one that drives the display (measured with an NVIDIA GPU rendering and an AMD one
  // presenting), D3D12 presentation pauses for about 20-25 ms every 5 s whenever frames are fast
  // (uncapped, or vsync on a fast display); Vulkan does not. Players on hybrid laptops reported a
  // shaking camera on D3D12 that Vulkan fixed. A GPU with no output is how DXGI shows that it is
  // not driving the display. Only NVIDIA: on AMD, Vulkan's GPU time was about 20% longer than
  // D3D12's here, so AMD keeps D3D12. Intel Arc goes to Vulkan for what D3D12 draws wrongly on
  // it (AutoVulkan, backend_choice.h); Intel's other graphics keep D3D12.
  const backend::RenderingAdapter gpu = backend::d3d12::DescribeRenderingAdapter(preferred_adapter);
  if (!gpu.found) {
    REXLOG_INFO("[gpu] graphics_backend auto: D3D12 (DXGI lists no adapter to look at)");
    return Backend::kD3D12;
  }
  const AutoVulkan reason = AutoVulkanFor(gpu.vendor_id, gpu.name, gpu.has_outputs);
  const bool vulkan = reason != AutoVulkan::kNo;
  const char* why = "";
  if (reason == AutoVulkan::kHybridNvidia) {
    why = ": it renders for a display driven by another GPU, where D3D12 presents with pauses";
  } else if (reason == AutoVulkan::kIntelArc) {
    why = ": Intel Arc draws textures and foliage wrongly with D3D12";
  }
  REXLOG_INFO("[gpu] graphics_backend auto: {} (GPU '{}', vendor {:#06x} {}, {}{})",
              vulkan ? "Vulkan" : "D3D12", gpu.name, gpu.vendor_id,
              VendorName(gpu.vendor_id),
              gpu.has_outputs ? "has a display output" : "no display output", why);
  if (!vulkan) {
    return Backend::kD3D12;
  }
  adapter = gpu.name;
  return Backend::kVulkan;
#else
  (void)preferred_adapter;
  return kDefaultBackend;
#endif
}

bool AutoBackendIsVulkan(const std::string& preferred_adapter, std::string* adapter) {
  std::string chosen;
  const bool vulkan = ChooseAutoBackend(preferred_adapter, chosen) == Backend::kVulkan;
  if (adapter) {
    *adapter = chosen;
  }
  return vulkan;
}

int XeniaAdapterIndex(bool vulkan, const std::string& preferred_adapter) {
  if (vulkan) {
#if defined(LARECOMP_GPU_HAS_VULKAN)
    return backend::vulkan::DeviceIndexFor(preferred_adapter);
#else
    return -1;
#endif
  }
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  const backend::RenderingAdapter gpu = backend::d3d12::DescribeRenderingAdapter(preferred_adapter);
  return gpu.found ? gpu.index : -1;
#else
  return -1;
#endif
}

bool RunVulkanStartProbeChild() {
#if defined(LARECOMP_GPU_HAS_VULKAN)
  SelectBackend(Backend::kVulkan);
  return backend::vulkan::ProbeStart();
#else
  return true;
#endif
}

namespace backend {

bool EnableDebugLayer() {
  return MCLA_GPU_ACTIVE(EnableDebugLayer());
}

void InstallDebugMessageSink(plume::RenderDevice* device, bool requested) {
  MCLA_GPU_ACTIVE(InstallDebugMessageSink(device, requested));
}

LiveObjectReport::~LiveObjectReport() {
  if (debug_device_) {
    MCLA_GPU_ACTIVE(ReleaseDebugDevice(debug_device_));
  }
}

void LiveObjectReport::Capture(plume::RenderDevice* device) {
  if (!debug_device_) {
    debug_device_ = MCLA_GPU_ACTIVE(CaptureDebugDevice(device));
  }
}

void LiveObjectReport::ReportAndRelease() {
  if (!debug_device_) {
    return;
  }
  void* debug_device = debug_device_;
  debug_device_ = nullptr;
  MCLA_GPU_ACTIVE(ReportLiveObjects(debug_device));
}

std::unique_ptr<plume::RenderInterface> CreateInterface() {
  return MCLA_GPU_ACTIVE(CreateInterface());
}

std::unique_ptr<plume::RenderPipeline> CreateGraphicsPipeline(
    plume::RenderDevice& device, const plume::RenderGraphicsPipelineDesc& desc, std::string& failure) {
  PipelineDebugCapture capture;
  auto pipeline = device.createGraphicsPipeline(desc);
  if (!IsNullBacked(pipeline.get())) {
    return pipeline;
  }

  failure = pipeline ? MCLA_GPU_ACTIVE(DescribeGraphicsPipelineFailure(*pipeline))
                     : "Plume returned no pipeline wrapper";
  if (!capture.text().empty()) {
    failure += "; debug layer: ";
    failure += capture.text();
  }
  return nullptr;
}

bool IsNullBacked(const plume::RenderTexture* texture) {
  return MCLA_GPU_ACTIVE(IsNullBacked(texture));
}

bool IsNullBacked(const plume::RenderTextureView* view) {
  return MCLA_GPU_ACTIVE(IsNullBacked(view));
}

bool IsNullBacked(const plume::RenderBuffer* buffer) {
  return MCLA_GPU_ACTIVE(IsNullBacked(buffer));
}

bool IsNullBacked(const plume::RenderPipeline* graphics_pipeline) {
  return MCLA_GPU_ACTIVE(IsNullBacked(graphics_pipeline));
}

bool IsNullBackedCompute(const plume::RenderPipeline* compute_pipeline) {
  return MCLA_GPU_ACTIVE(IsNullBackedCompute(compute_pipeline));
}

bool IsNullBacked(const plume::RenderPipelineLayout* layout) {
  return MCLA_GPU_ACTIVE(IsNullBacked(layout));
}

bool IsNullBacked(const plume::RenderShader* shader) {
  return MCLA_GPU_ACTIVE(IsNullBacked(shader));
}

bool IsNullBacked(const plume::RenderSampler* sampler) {
  return MCLA_GPU_ACTIVE(IsNullBacked(sampler));
}

bool IsNullBacked(const plume::RenderQueryPool* pool) {
  return MCLA_GPU_ACTIVE(IsNullBacked(pool));
}

QueryReadback ReadQueryResults(plume::RenderQueryPool& pool) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    return d3d12::ReadQueryResults(pool);
  }
#endif
  pool.queryResults();
  return {pool.getResults()};
}

bool IsNullBacked(const plume::RenderCommandQueue* queue) {
  return MCLA_GPU_ACTIVE(IsNullBacked(queue));
}

bool IsNullBacked(const plume::RenderFramebuffer* framebuffer) {
  return MCLA_GPU_ACTIVE(IsNullBacked(framebuffer));
}

bool DescriptorSetAllocated(const plume::RenderDescriptorSet* set, uint32_t view_count,
                            uint32_t sampler_count) {
  return MCLA_GPU_ACTIVE(DescriptorSetAllocated(set, view_count, sampler_count));
}

bool TimestampsSupported(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(TimestampsSupported(device));
}

std::string RequirementProblem(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(RequirementProblem(device));
}

std::string DescribeDevice(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(DescribeDevice(device));
}

AdapterIds QueryAdapterIds(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(QueryAdapterIds(device));
}

std::string DescribeCapabilities(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(DescribeCapabilities(device));
}

AliasedTargets CreateAliasedTargets(plume::RenderDevice* device,
                                    const plume::RenderTextureDesc& first,
                                    const plume::RenderTextureDesc& second) {
  const auto valid = [](const plume::RenderTextureDesc& desc) {
    return desc.dimension == plume::RenderTextureDimension::TEXTURE_2D &&
           desc.width != 0 && desc.height != 0 && desc.arraySize == 1 &&
           desc.mipLevels == 1 && desc.multisampling.sampleCount == 1 &&
           desc.flags == plume::RenderTextureFlag::RENDER_TARGET && !desc.optimizedClearValue &&
           (desc.format == plume::RenderFormat::R16_FLOAT ||
            desc.format == plume::RenderFormat::R16G16B16A16_FLOAT);
  };
  if (!device || !valid(first) || !valid(second)) {
    return {};
  }
  return MCLA_GPU_ACTIVE(CreateAliasedTargets(device, first, second));
}

void ActivateAliasedTarget(plume::RenderCommandList* list, plume::RenderTexture* texture) {
  MCLA_GPU_ACTIVE(ActivateAliasedTarget(list, texture));
}

bool SupportsPackedColourTarget(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(SupportsPackedColourTarget(device));
}

VideoMemory QueryVideoMemory(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(QueryVideoMemory(device));
}

std::string DescribeVideoMemory(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(DescribeVideoMemory(device));
}

std::string DefaultAdapterName() {
  return MCLA_GPU_ACTIVE(DefaultAdapterName());
}

void* CreateLossProbe(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(CreateLossProbe(device));
}

void DestroyLossProbe(plume::RenderDevice* device, void* probe) {
  MCLA_GPU_ACTIVE(DestroyLossProbe(device, probe));
}

bool StopBackgroundWork(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(StopBackgroundWork(device));
}

int64_t DeviceRemovedReason(plume::RenderDevice* device, void* probe) {
  return MCLA_GPU_ACTIVE(DeviceRemovedReason(device, probe));
}

std::vector<std::string> DescribeDeviceFault(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(DescribeDeviceFault(device));
}

bool EnableCrashDiagnostics() {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    return d3d12::ConfigureDred();
  }
#endif
#if defined(LARECOMP_GPU_HAS_METAL)
  if (ActiveBackend() == Backend::kMetal) return false;
#endif
  return true;
}

void NameCrashQueue(plume::RenderCommandQueue* queue) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    d3d12::NameCrashQueue(queue);
  }
#endif
}

void NameCrashList(plume::RenderCommandList* list, uint32_t slot, uint32_t batch) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    d3d12::NameCrashList(list, slot, batch);
  }
#endif
}

void RecordCrashPass(plume::RenderCommandList* list, std::string_view label) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  // The caller only records DRED markers on D3D12.
  d3d12::RecordCrashPass(list, label);
#endif
}

bool ForceDeviceRemoval(plume::RenderDevice* device) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    return d3d12::ForceDeviceRemoval(device);
  }
#endif
  return false;
}

std::string DescribeLossReporting(plume::RenderDevice* device, void* probe, bool diagnostics) {
  return MCLA_GPU_ACTIVE(DescribeLossReporting(device, probe, diagnostics));
}

bool QueryPresentStatistics(plume::RenderSwapChain* swap_chain, PresentStatistics& out) {
  return MCLA_GPU_ACTIVE(QueryPresentStatistics(swap_chain, out));
}

bool NeedsSwapChainResize(const plume::RenderSwapChain& swap_chain, bool needs_recovery) {
  return MCLA_GPU_ACTIVE(NeedsSwapChainResize(swap_chain, needs_recovery));
}

PresentResult PresentD3D12Nowait(plume::RenderSwapChain* swap_chain) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    return d3d12::PresentNowait(swap_chain);
  }
#else
  (void)swap_chain;
#endif
  return PresentResult::kFailed;
}

bool SharesNativeQueue(const plume::RenderCommandQueue* render_queue,
                       const plume::RenderCommandQueue* present_queue) {
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == Backend::kVulkan) {
    return vulkan::SharesNativeQueue(render_queue, present_queue);
  }
#endif
  (void)render_queue;
  (void)present_queue;
  return false;
}

void ShareNativeQueue(plume::RenderCommandQueue* render_queue,
                      plume::RenderCommandQueue* present_queue) {
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == Backend::kVulkan) {
    vulkan::ShareNativeQueue(render_queue, present_queue);
    return;
  }
#endif
  (void)render_queue;
  (void)present_queue;
}

AcquireResult TryAcquireVulkanImage(plume::RenderSwapChain* swap_chain,
                                    plume::RenderCommandSemaphore* signal, uint32_t* image) {
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == Backend::kVulkan) {
    return vulkan::TryAcquireImage(swap_chain, signal, image);
  }
#else
  (void)swap_chain;
  (void)signal;
  (void)image;
#endif
  return AcquireResult::kFailed;
}

NativeDevice NativeDeviceOf(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(NativeDeviceOf(device));
}

std::unique_ptr<IndirectCompute> CreateIndirectCompute(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(CreateIndirectCompute(device));
}

void* NativeListHandle(plume::RenderCommandList* list) {
  return MCLA_GPU_ACTIVE(NativeListHandle(list));
}

void* NativeTextureHandle(const plume::RenderTexture* texture) {
  return MCLA_GPU_ACTIVE(NativeTextureHandle(texture));
}

NativeImage NativeImageOf(const plume::RenderTexture* texture, ImageUse use) {
  return MCLA_GPU_ACTIVE(NativeImageOf(texture, use));
}

uint32_t RenderingAdapterVendor(const std::string& preferred_adapter) {
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  return d3d12::DescribeRenderingAdapter(preferred_adapter).vendor_id;
#else
  (void)preferred_adapter;
  return 0;
#endif
}

void InvalidateAfterExternalWork(plume::RenderCommandList* list) {
  MCLA_GPU_ACTIVE(InvalidateAfterExternalWork(list));
}

void ForgetImageContents(plume::RenderTexture* texture) {
  MCLA_GPU_ACTIVE(ForgetImageContents(texture));
}

UpscalerSupport QueryUpscalerSupport(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(QueryUpscalerSupport(device));
}

WaveOps QueryWaveOps(plume::RenderDevice* device) {
  return MCLA_GPU_ACTIVE(QueryWaveOps(device));
}

SwapChainFactoryScope::SwapChainFactoryScope(plume::RenderDevice* device,
                                             bool (*wrap)(void** factory))
    : device_(device) {
  if (device_ && wrap) {
    void* original = nullptr;
    void* wrapper = nullptr;
    if (MCLA_GPU_ACTIVE(BeginSwapChainFactory(device_, wrap, &original, &wrapper))) {
      original_ = original;
      wrapper_ = wrapper;
    }
  }
}

SwapChainFactoryScope::~SwapChainFactoryScope() {
  if (wrapper_) {
    MCLA_GPU_ACTIVE(EndSwapChainFactory(device_, original_, wrapper_));
  }
}

}  // namespace backend

}  // namespace mcla::gpu

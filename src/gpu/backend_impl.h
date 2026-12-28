#pragma once
// MCLA GPU renderer -- the per-backend halves of backend.h. Each compiled
// backend implements this set in its own translation unit (backend_d3d12.cpp,
// backend_vulkan.cpp, the only two that include a backend's Plume header);
// backend.cpp forwards every backend.h call to the active one.

#include <cstddef>

#include "backend.h"

namespace mcla::gpu::backend {

// The APIs deliver creation diagnostics on the calling thread. Keep the
// messages with that call even when background pipeline workers run in parallel.
class PipelineDebugCapture {
 public:
  PipelineDebugCapture() : previous_(active_) { active_ = this; }
  ~PipelineDebugCapture() { active_ = previous_; }
  PipelineDebugCapture(const PipelineDebugCapture&) = delete;
  PipelineDebugCapture& operator=(const PipelineDebugCapture&) = delete;

  std::string_view text() const { return {text_, length_}; }

  static void Append(const char* message) noexcept {
    if (!active_ || !message || !*message) {
      return;
    }
    if (active_->length_) {
      active_->AppendText(" | ");
    }
    active_->AppendText(message);
  }

 private:
  void AppendText(const char* text) noexcept {
    while (*text && length_ < sizeof(text_)) {
      const char ch = *text++;
      text_[length_++] = ch == '\r' || ch == '\n' ? ' ' : ch;
    }
  }

  inline static thread_local PipelineDebugCapture* active_ = nullptr;
  PipelineDebugCapture* previous_;
  char text_[2048];
  std::size_t length_ = 0;
};

// The GPU the renderer will run on, as DXGI lists it (d3d12::DescribeRenderingAdapter). Asked
// before any backend exists, to decide graphics_backend = "auto" (ChooseAutoBackend, backend.h).
struct RenderingAdapter {
  bool found = false;       // DXGI lists an adapter the renderer can use
  std::string name;         // DXGI's description: the name Plume and mcla_gpu_adapter match on
  uint32_t vendor_id = 0;   // PCI vendor id: 0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel
  bool has_outputs = true;  // a display is connected to it; true when DXGI could not say
  int index = -1;           // its number in IDXGIFactory1's order, which the SDK's d3d12_adapter counts
};

#if defined(LARECOMP_GPU_HAS_D3D12)
namespace d3d12 {
bool EnableDebugLayer();
bool ConfigureDred();
void NameCrashQueue(plume::RenderCommandQueue* queue);
void NameCrashList(plume::RenderCommandList* list, uint32_t slot, uint32_t batch);
void RecordCrashPass(plume::RenderCommandList* list, std::string_view label);
bool ForceDeviceRemoval(plume::RenderDevice* device);
void InstallDebugMessageSink(plume::RenderDevice* device, bool requested);
// LiveObjectReport: the device's debug interface (an ID3D12DebugDevice*), or null.
void* CaptureDebugDevice(plume::RenderDevice* device);
void ReportLiveObjects(void* debug_device);  // and releases it
void ReleaseDebugDevice(void* debug_device);
std::unique_ptr<plume::RenderInterface> CreateInterface();
std::string DescribeGraphicsPipelineFailure(const plume::RenderPipeline& pipeline);
bool IsNullBacked(const plume::RenderTexture* texture);
bool IsNullBacked(const plume::RenderTextureView* view);
bool IsNullBacked(const plume::RenderBuffer* buffer);
bool IsNullBacked(const plume::RenderPipeline* graphics_pipeline);
bool IsNullBackedCompute(const plume::RenderPipeline* compute_pipeline);
bool IsNullBacked(const plume::RenderPipelineLayout* layout);
bool IsNullBacked(const plume::RenderShader* shader);
bool IsNullBacked(const plume::RenderSampler* sampler);
bool IsNullBacked(const plume::RenderQueryPool* pool);
QueryReadback ReadQueryResults(plume::RenderQueryPool& pool);
bool IsNullBacked(const plume::RenderCommandQueue* queue);
bool IsNullBacked(const plume::RenderFramebuffer* framebuffer);
bool DescriptorSetAllocated(const plume::RenderDescriptorSet* set, uint32_t view_count,
                            uint32_t sampler_count);
bool TimestampsSupported(plume::RenderDevice* device);
std::string DescribeDevice(plume::RenderDevice* device);
AdapterIds QueryAdapterIds(plume::RenderDevice* device);
std::string DescribeCapabilities(plume::RenderDevice* device);
std::string RequirementProblem(plume::RenderDevice* device);
std::string DescribeVideoMemory(plume::RenderDevice* device);
VideoMemory QueryVideoMemory(plume::RenderDevice* device);
AliasedTargets CreateAliasedTargets(plume::RenderDevice* device,
                                    const plume::RenderTextureDesc& first,
                                    const plume::RenderTextureDesc& second);
void ActivateAliasedTarget(plume::RenderCommandList* list, plume::RenderTexture* texture);
bool SupportsPackedColourTarget(plume::RenderDevice* device);
void* CreateLossProbe(plume::RenderDevice* device);
void DestroyLossProbe(plume::RenderDevice* device, void* probe);
bool StopBackgroundWork(plume::RenderDevice* device);
int64_t DeviceRemovedReason(plume::RenderDevice* device, void* probe);
std::vector<std::string> DescribeDeviceFault(plume::RenderDevice* device);
std::string DescribeLossReporting(plume::RenderDevice* device, void* probe, bool diagnostics);
bool QueryPresentStatistics(plume::RenderSwapChain* swap_chain, PresentStatistics& out);
bool NeedsSwapChainResize(const plume::RenderSwapChain& swap_chain, bool needs_recovery);
PresentResult PresentNowait(plume::RenderSwapChain* swap_chain);
std::string DefaultAdapterName();
RenderingAdapter DescribeRenderingAdapter(const std::string& preferred_adapter);
NativeDevice NativeDeviceOf(plume::RenderDevice* device);
void* NativeListHandle(plume::RenderCommandList* list);
std::unique_ptr<IndirectCompute> CreateIndirectCompute(plume::RenderDevice* device);
void* NativeTextureHandle(const plume::RenderTexture* texture);
NativeImage NativeImageOf(const plume::RenderTexture* texture, ImageUse use);
void InvalidateAfterExternalWork(plume::RenderCommandList* list);
void ForgetImageContents(plume::RenderTexture* texture);
UpscalerSupport QueryUpscalerSupport(plume::RenderDevice* device);
WaveOps QueryWaveOps(plume::RenderDevice* device);
// SwapChainFactoryScope: the factory replaced by its wrapper (`original`, `wrapper` filled), and put
// back and the wrapper released.
bool BeginSwapChainFactory(plume::RenderDevice* device, bool (*wrap)(void** factory), void** original,
                           void** wrapper);
void EndSwapChainFactory(plume::RenderDevice* device, void* original, void* wrapper);
}  // namespace d3d12
#endif

#if defined(LARECOMP_GPU_HAS_VULKAN)
namespace vulkan {
AcquireResult TryAcquireImage(plume::RenderSwapChain* swap_chain,
                              plume::RenderCommandSemaphore* signal, uint32_t* image);
bool SharesNativeQueue(const plume::RenderCommandQueue* render_queue,
                       const plume::RenderCommandQueue* present_queue);
void ShareNativeQueue(plume::RenderCommandQueue* render_queue,
                      plume::RenderCommandQueue* present_queue);
bool EnableDebugLayer();
void InstallDebugMessageSink(plume::RenderDevice* device, bool requested);
void* CaptureDebugDevice(plume::RenderDevice* device);
void ReportLiveObjects(void* debug_device);
void ReleaseDebugDevice(void* debug_device);
std::unique_ptr<plume::RenderInterface> CreateInterface();
std::string DescribeGraphicsPipelineFailure(const plume::RenderPipeline& pipeline);
bool IsNullBacked(const plume::RenderTexture* texture);
bool IsNullBacked(const plume::RenderTextureView* view);
bool IsNullBacked(const plume::RenderBuffer* buffer);
bool IsNullBacked(const plume::RenderPipeline* graphics_pipeline);
bool IsNullBackedCompute(const plume::RenderPipeline* compute_pipeline);
bool IsNullBacked(const plume::RenderPipelineLayout* layout);
bool IsNullBacked(const plume::RenderShader* shader);
bool IsNullBacked(const plume::RenderSampler* sampler);
bool IsNullBacked(const plume::RenderQueryPool* pool);
bool IsNullBacked(const plume::RenderCommandQueue* queue);
bool IsNullBacked(const plume::RenderFramebuffer* framebuffer);
bool DescriptorSetAllocated(const plume::RenderDescriptorSet* set, uint32_t view_count,
                            uint32_t sampler_count);
bool TimestampsSupported(plume::RenderDevice* device);
std::string DescribeDevice(plume::RenderDevice* device);
AdapterIds QueryAdapterIds(plume::RenderDevice* device);
std::string DescribeCapabilities(plume::RenderDevice* device);
std::string RequirementProblem(plume::RenderDevice* device);
std::string DescribeVideoMemory(plume::RenderDevice* device);
VideoMemory QueryVideoMemory(plume::RenderDevice* device);
AliasedTargets CreateAliasedTargets(plume::RenderDevice* device,
                                    const plume::RenderTextureDesc& first,
                                    const plume::RenderTextureDesc& second);
void ActivateAliasedTarget(plume::RenderCommandList* list, plume::RenderTexture* texture);
bool SupportsPackedColourTarget(plume::RenderDevice* device);
void* CreateLossProbe(plume::RenderDevice* device);
void DestroyLossProbe(plume::RenderDevice* device, void* probe);
bool StopBackgroundWork(plume::RenderDevice* device);
int64_t DeviceRemovedReason(plume::RenderDevice* device, void* probe);
std::vector<std::string> DescribeDeviceFault(plume::RenderDevice* device);
std::string DescribeLossReporting(plume::RenderDevice* device, void* probe, bool diagnostics);
bool QueryPresentStatistics(plume::RenderSwapChain* swap_chain, PresentStatistics& out);
bool NeedsSwapChainResize(const plume::RenderSwapChain& swap_chain, bool needs_recovery);
std::string DefaultAdapterName();
NativeDevice NativeDeviceOf(plume::RenderDevice* device);
void* NativeListHandle(plume::RenderCommandList* list);
std::unique_ptr<IndirectCompute> CreateIndirectCompute(plume::RenderDevice* device);
void* NativeTextureHandle(const plume::RenderTexture* texture);
NativeImage NativeImageOf(const plume::RenderTexture* texture, ImageUse use);
void InvalidateAfterExternalWork(plume::RenderCommandList* list);
void ForgetImageContents(plume::RenderTexture* texture);
UpscalerSupport QueryUpscalerSupport(plume::RenderDevice* device);
WaveOps QueryWaveOps(plume::RenderDevice* device);
bool BeginSwapChainFactory(plume::RenderDevice* device, bool (*wrap)(void** factory), void** original,
                           void** wrapper);
void EndSwapChainFactory(plume::RenderDevice* device, void* original, void* wrapper);
// The Vulkan device the SDK's emulated GPU should be given (its vulkan_device counts devices in the
// loader's order), asked before any Plume device exists: the device named `name`, else the first of
// the best type (discrete, then integrated, virtual, CPU: Plume's own order). -1: none found.
int DeviceIndexFor(const std::string& name);
// How many Vulkan devices that are not the CPU this PC has, from a throwaway instance; `name` gets the first one's. 0 also
// without a loader or a driver for it, -1 when the question could not be asked.
int HardwareDeviceCount(std::string& name);
// The child preflight's Vulkan check: a throwaway instance, the device enumeration and its properties, and one
// graphics device made and destroyed. True when all of it worked. A crash in the loader or a layer ends this process
// before it returns; the parent reads its exit code.
bool ProbeStart();
}  // namespace vulkan
#endif

#if defined(LARECOMP_GPU_HAS_METAL)
namespace metal {
bool EnableDebugLayer();
void InstallDebugMessageSink(plume::RenderDevice*, bool);
void* CaptureDebugDevice(plume::RenderDevice*);
void ReportLiveObjects(void*);
void ReleaseDebugDevice(void*);
std::unique_ptr<plume::RenderInterface> CreateInterface();
std::string DescribeGraphicsPipelineFailure(const plume::RenderPipeline&);
bool IsNullBacked(const plume::RenderTexture*);
bool IsNullBacked(const plume::RenderTextureView*);
bool IsNullBacked(const plume::RenderBuffer*);
bool IsNullBacked(const plume::RenderPipeline*);
bool IsNullBackedCompute(const plume::RenderPipeline*);
bool IsNullBacked(const plume::RenderPipelineLayout*);
bool IsNullBacked(const plume::RenderShader*);
bool IsNullBacked(const plume::RenderSampler*);
bool IsNullBacked(const plume::RenderQueryPool*);
bool IsNullBacked(const plume::RenderCommandQueue*);
bool IsNullBacked(const plume::RenderFramebuffer*);
bool DescriptorSetAllocated(const plume::RenderDescriptorSet*, uint32_t, uint32_t);
bool TimestampsSupported(plume::RenderDevice*);
std::string DescribeDevice(plume::RenderDevice*);
AdapterIds QueryAdapterIds(plume::RenderDevice*);
std::string DescribeCapabilities(plume::RenderDevice*);
std::string RequirementProblem(plume::RenderDevice*);
std::string DescribeVideoMemory(plume::RenderDevice*);
VideoMemory QueryVideoMemory(plume::RenderDevice*);
AliasedTargets CreateAliasedTargets(plume::RenderDevice*, const plume::RenderTextureDesc&, const plume::RenderTextureDesc&);
void ActivateAliasedTarget(plume::RenderCommandList*, plume::RenderTexture*);
bool SupportsPackedColourTarget(plume::RenderDevice*);
void* CreateLossProbe(plume::RenderDevice*);
void DestroyLossProbe(plume::RenderDevice*, void*);
bool StopBackgroundWork(plume::RenderDevice*);
int64_t DeviceRemovedReason(plume::RenderDevice*, void*);
std::vector<std::string> DescribeDeviceFault(plume::RenderDevice*);
std::string DescribeLossReporting(plume::RenderDevice*, void*, bool);
bool QueryPresentStatistics(plume::RenderSwapChain*, PresentStatistics&);
bool NeedsSwapChainResize(const plume::RenderSwapChain&, bool);
std::string DefaultAdapterName();
NativeDevice NativeDeviceOf(plume::RenderDevice*);
void* NativeListHandle(plume::RenderCommandList*);
std::unique_ptr<IndirectCompute> CreateIndirectCompute(plume::RenderDevice*);
void* NativeTextureHandle(const plume::RenderTexture*);
NativeImage NativeImageOf(const plume::RenderTexture*, ImageUse);
void InvalidateAfterExternalWork(plume::RenderCommandList*);
void ForgetImageContents(plume::RenderTexture*);
UpscalerSupport QueryUpscalerSupport(plume::RenderDevice*);
WaveOps QueryWaveOps(plume::RenderDevice*);
bool BeginSwapChainFactory(plume::RenderDevice*, bool (*)(void**), void**, void**);
void EndSwapChainFactory(plume::RenderDevice*, void*, void*);
}  // namespace metal
#endif

}  // namespace mcla::gpu::backend

#include "backend_impl.h"
#include "metal_frame_generation_fence.h"
#include "metal_timestamp.h"
#include <plume_metal.h>
#include <format>

namespace plume {
std::unique_ptr<RenderInterface> CreateMetalInterface();
}

// The non-Windows frame-generation pacer uses the same bounded-wait seam.
namespace mcla::gpu::backend::vulkan {
bool WaitFrameGenerationFence(plume::RenderCommandFence* fence, uint64_t timeout_ns) {
  auto* native = dynamic_cast<plume::MetalCommandFence*>(fence);
  return native && metal_fg::WaitFence(native->semaphore, timeout_ns);
}
}

namespace mcla::gpu::backend::metal {
metal_timestamp::Sample SampleTimestamp(plume::RenderDevice* p) {
  metal_timestamp::Sample sample;
  auto* device = static_cast<plume::MetalDevice*>(p);
  if (device && device->mtl) device->mtl->sampleTimestamps(&sample.cpu, &sample.gpu);
  return sample;
}
bool EnableDebugLayer() { return false; }
void InstallDebugMessageSink(plume::RenderDevice*, bool) {}
void* CaptureDebugDevice(plume::RenderDevice*) { return nullptr; }
void ReportLiveObjects(void*) {}
void ReleaseDebugDevice(void*) {}
std::unique_ptr<plume::RenderInterface> CreateInterface() { return plume::CreateMetalInterface(); }
std::string DescribeGraphicsPipelineFailure(const plume::RenderPipeline&) { return {}; }
bool IsNullBacked(const plume::RenderTexture* p) {
  if (!p) return true;
  if (dynamic_cast<const plume::MetalDrawable*>(p)) return false;
  const auto* texture = dynamic_cast<const plume::MetalTexture*>(p);
  return !texture || !texture->mtl;
}
bool IsNullBacked(const plume::RenderTextureView* p) {
  return !p || !static_cast<const plume::MetalTextureView*>(p)->texture;
}
bool IsNullBacked(const plume::RenderBuffer* p) {
  return !p || !static_cast<const plume::MetalBuffer*>(p)->mtl;
}
bool IsNullBacked(const plume::RenderPipeline* p) {
  return !p || !static_cast<const plume::MetalGraphicsPipeline*>(p)->state.renderPipelineState;
}
bool IsNullBackedCompute(const plume::RenderPipeline* p) {
  return !p || !static_cast<const plume::MetalComputePipeline*>(p)->state.pipelineState;
}
bool IsNullBacked(const plume::RenderPipelineLayout* p) { return !p; }
bool IsNullBacked(const plume::RenderShader* p) { return !p || !static_cast<const plume::MetalShader*>(p)->library; }
bool IsNullBacked(const plume::RenderSampler* p) { return !p || !static_cast<const plume::MetalSampler*>(p)->state; }
bool IsNullBacked(const plume::RenderQueryPool* p) { return !p || !static_cast<const plume::MetalQueryPool*>(p)->sampleBuffer; }
bool IsNullBacked(const plume::RenderCommandQueue* p) { return !p || !static_cast<const plume::MetalCommandQueue*>(p)->mtl; }
bool IsNullBacked(const plume::RenderFramebuffer* p) { return !p; }
bool DescriptorSetAllocated(const plume::RenderDescriptorSet* p, uint32_t, uint32_t) {
  const auto* set = static_cast<const plume::MetalDescriptorSet*>(p);
  return set && set->setLayout && set->argumentBuffer.mtl;
}
bool TimestampsSupported(plume::RenderDevice* p) {
  return p && static_cast<plume::MetalDevice*>(p)->timestampCounterSet;
}
std::string DescribeDevice(plume::RenderDevice* p) { return p ? p->getDescription().name : ""; }
AdapterIds QueryAdapterIds(plume::RenderDevice*) { return {}; }
std::string DescribeCapabilities(plume::RenderDevice* p) {
  if (!p) return {};
  auto* d = static_cast<plume::MetalDevice*>(p);
  if (!d->mtl) return {};
  const auto& c = p->getCapabilities();
  return std::format("Metal argument buffer tier {} | bindless={} bda={} uma={} | D24S8 supported by Metal={}",
                     d->useArgumentBuffersTier2 ? 2 : 1, c.descriptorIndexing,
                     c.bufferDeviceAddress, c.uma, d->mtl->depth24Stencil8PixelFormatSupported());
}
std::string RequirementProblem(plume::RenderDevice*) { return {}; }
VideoMemory QueryVideoMemory(plume::RenderDevice* p) {
  auto* d = static_cast<plume::MetalDevice*>(p);
  return d && d->mtl ? VideoMemory{d->mtl->currentAllocatedSize(), d->mtl->recommendedMaxWorkingSetSize()} : VideoMemory{};
}
std::string DescribeVideoMemory(plume::RenderDevice*) { return "Metal recommended working set and current allocations"; }
AliasedTargets CreateAliasedTargets(plume::RenderDevice*, const plume::RenderTextureDesc&, const plume::RenderTextureDesc&) { return {}; }
void ActivateAliasedTarget(plume::RenderCommandList*, plume::RenderTexture*) {}
bool SupportsPackedColourTarget(plume::RenderDevice*) { return false; }
void* CreateLossProbe(plume::RenderDevice*) { return nullptr; }
void DestroyLossProbe(plume::RenderDevice*, void*) {}
bool StopBackgroundWork(plume::RenderDevice*) { return false; }
int64_t DeviceRemovedReason(plume::RenderDevice* p, void*) {
  auto* device = static_cast<plume::MetalDevice*>(p);
  return device ? device->commandBufferError->load(std::memory_order_acquire) : 0;
}
std::vector<std::string> DescribeDeviceFault(plume::RenderDevice*) { return {}; }
std::string DescribeLossReporting(plume::RenderDevice*, void*, bool) { return "Metal command-buffer failures are reported on completion"; }
bool QueryPresentStatistics(plume::RenderSwapChain*, PresentStatistics&) { return false; }
bool NeedsSwapChainResize(const plume::RenderSwapChain& chain, bool recovery) { return recovery || chain.needsResize(); }
std::string DefaultAdapterName() { return {}; }
NativeDevice NativeDeviceOf(plume::RenderDevice*) { return {}; }
void* NativeListHandle(plume::RenderCommandList*) { return nullptr; }
namespace {
class MetalIndirectCompute final : public IndirectCompute {
 public:
  plume::RenderBuffer* arguments() const override { return buffer.get(); }
  void Dispatch(plume::RenderCommandList& list) const override {
    auto& metalList = static_cast<plume::MetalCommandList&>(list);
    if (!metalList.mtl || !buffer || !buffer->mtl || !metalList.activeComputeState) return;
    metalList.checkActiveComputeEncoder();
    if (!metalList.activeComputeEncoder) return;
    metalList.activeComputeEncoder->memoryBarrier(MTL::BarrierScopeBuffers);
    const MTL::Size threadGroupSize = MTL::Size::Make(
        std::max(1u, metalList.activeComputeState->threadGroupSizeX),
        std::max(1u, metalList.activeComputeState->threadGroupSizeY),
        std::max(1u, metalList.activeComputeState->threadGroupSizeZ));
    metalList.activeComputeEncoder->dispatchThreadgroups(buffer->mtl, 0, threadGroupSize);
  }
  std::unique_ptr<plume::MetalBuffer> buffer;
};
}  // namespace

std::unique_ptr<IndirectCompute> CreateIndirectCompute(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::MetalDevice*>(device);
  if (!dev || !dev->mtl) return nullptr;
  auto buf = std::make_unique<plume::MetalBuffer>(
      dev, nullptr,
      plume::RenderBufferDesc::DefaultBuffer(
          sizeof(MTL::DispatchThreadgroupsIndirectArguments),
          plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS));
  if (!buf || !buf->mtl) return nullptr;
  buf->setName("ssr tile dispatch arguments");
  auto result = std::make_unique<MetalIndirectCompute>();
  result->buffer = std::move(buf);
  return result;
}
void* NativeTextureHandle(const plume::RenderTexture*) { return nullptr; }
NativeImage NativeImageOf(const plume::RenderTexture*, ImageUse) { return {}; }
void InvalidateAfterExternalWork(plume::RenderCommandList*) {}
void ForgetImageContents(plume::RenderTexture*) {}
UpscalerSupport QueryUpscalerSupport(plume::RenderDevice*) { return {false, "FidelityFX is unavailable on Metal", {}}; }
WaveOps QueryWaveOps(plume::RenderDevice* device) {
  auto* dev = static_cast<plume::MetalDevice*>(device);
  if (!dev || !dev->mtl) return {};
  // Apple Silicon Metal 3.2 supports simd_is_first, simd_ballot, and simd_sum in compute shaders.
  const bool apple = dev->mtl->supportsFamily(MTL::GPUFamilyApple7) || dev->mtl->supportsFamily(MTL::GPUFamilyMetal3);
  return {true, apple, apple, apple, apple};
}
bool BeginSwapChainFactory(plume::RenderDevice*, bool (*)(void**), void**, void**) { return false; }
void EndSwapChainFactory(plume::RenderDevice*, void*, void*) {}
}  // namespace mcla::gpu::backend::metal

#pragma once
// ===========================================================================
// MCLA GPU renderer -- the graphics backend this process runs
// ===========================================================================
// Every backend the platform has is built in (CMake LARECOMP_GPU_BACKENDS:
// D3D12 and Vulkan on Windows, Vulkan elsewhere) and one of them runs, picked
// at startup from the SDK's graphics_backend cvar -- the same cvar that picks
// the backend of the SDK's emulated GPU. Device::Initialize selects it before the interface exists, and it is
// fixed for the process from then on. The two things that differ per backend
// -- the host shader blob format and how constant buffers reach a guest
// shader (D3D12 root CBVs, Vulkan buffer device addresses in a push constant)
// -- are asked of ActiveBackend() where they are used.
//
// Everything here is backend-neutral to include. The code that has to reach
// past the Plume interface into a backend's own objects lives in exactly two
// translation units, backend_d3d12.cpp and backend_vulkan.cpp, behind the
// functions declared at the bottom (backend.cpp picks the active one). No other
// file under gpu/ includes plume_d3d12.h or plume_vulkan.h.
// ===========================================================================

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <plume_render_interface.h>
#include "backend_choice.h"

#if !defined(LARECOMP_GPU_HAS_D3D12) && !defined(LARECOMP_GPU_HAS_VULKAN) && !defined(LARECOMP_GPU_HAS_METAL)
#error "no backend: CMake LARECOMP_GPU_BACKENDS defines LARECOMP_GPU_HAS_D3D12 and/or _VULKAN"
#endif

namespace mcla::gpu {

enum class PresentResult : uint8_t;
enum class AcquireResult : uint8_t;

// Whether this build carries `backend`.
constexpr bool BackendCompiled(Backend backend) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (backend == Backend::kD3D12) {
    return true;
  }
#endif
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (backend == Backend::kVulkan) {
    return true;
  }
#endif
#if defined(LARECOMP_GPU_HAS_METAL)
  if (backend == Backend::kMetal) return true;
#endif
  return false;
}

// What graphics_backend = "auto" runs, apart from the one case ChooseAutoBackend (below) moves to
// Vulkan: D3D12 where the build has it.
inline constexpr Backend kDefaultBackend =
    BackendCompiled(Backend::kD3D12) ? Backend::kD3D12 :
    BackendCompiled(Backend::kVulkan) ? Backend::kVulkan : Backend::kMetal;

inline constexpr CompiledBackends kCompiledBackends{
    BackendCompiled(Backend::kD3D12), BackendCompiled(Backend::kVulkan), BackendCompiled(Backend::kMetal)};

namespace detail {
// Written once, by SelectBackend on the UI thread before the render thread
// exists; only read after that.
inline Backend g_active_backend = kDefaultBackend;
}  // namespace detail

// The backend this process runs (kDefaultBackend before Device::Initialize).
inline Backend ActiveBackend() {
  return detail::g_active_backend;
}

// Device::Initialize only, before the interface exists, with a compiled backend.
void SelectBackend(Backend backend);

// "D3D12" / "Vulkan".
const char* BackendName(Backend backend);
inline const char* BackendName() {
  return BackendName(ActiveBackend());
}

// graphics_backend's text as a backend: "auto" is kDefaultBackend, "d3d12" and
// "vulkan" themselves. False for anything else, with kDefaultBackend in `out`.
// (Whoever starts the renderer refines "auto" with ChooseAutoBackend.)
bool ParseBackend(std::string_view text, Backend& out);

// graphics_backend = "auto": kDefaultBackend, except on Windows when the GPU the renderer will
// use is NVIDIA and has no display output (a hybrid laptop: that GPU renders, the integrated one
// drives the screen) or is Intel Arc. Those get Vulkan (AutoVulkanFor). `preferred_adapter` is mcla_gpu_adapter; the GPU is
// that one, else the one Device::Open takes by default (DefaultAdapterName, else Plume's rule).
// With Vulkan chosen, `adapter` is that GPU's name, for the Vulkan device to be created on
// (Plume's own Vulkan rule could take another); otherwise it is empty. Logs one line with the
// choice and why. Before SelectBackend; an explicit "d3d12" or "vulkan" never comes here.
Backend ChooseAutoBackend(const std::string& preferred_adapter, std::string& adapter);

// The format of the active backend's shader blobs: DXIL on D3D12, SPIR-V on
// Vulkan.
inline plume::RenderShaderFormat HostShaderFormat() {
  return ActiveBackend() == Backend::kD3D12 ? plume::RenderShaderFormat::DXIL
                                            : plume::RenderShaderFormat::SPIRV;
}

// Plume's Vulkan swap chain creates its VkSwapchainKHR in resize(), so a fresh
// one is empty until resized; the D3D12 one creates it in the constructor.
// (plume_vulkan.cpp VulkanSwapChain, reblue gpu/device.cpp CreateHostDevice.)
inline bool SwapChainNeedsInitialResize() {
  return ActiveBackend() == Backend::kVulkan;
}

// Everything below acts on the active backend.
namespace backend {

#if defined(LARECOMP_GPU_HAS_VULKAN)
namespace vulkan {
float SamplerLodBiasLimit(const plume::RenderDevice* device);
}
#endif

// The selected Vulkan device's absolute sampler bias limit in mip levels.
inline float SamplerLodBiasLimit(const plume::RenderDevice* device) {
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == Backend::kVulkan) {
    return vulkan::SamplerLodBiasLimit(device);
  }
#else
  (void)device;
#endif
  return std::numeric_limits<float>::infinity();
}

// Enables the D3D12 debug layer before the interface exists. Plume only does
// it itself when its own translation unit is built without NDEBUG, which no
// RelWithDebInfo build is. Returns false, and says why, when the request cannot
// be honoured (Vulkan, or no SDK layers installed). With the Agility SDK the
// layers DLL must be the one from the same release, next to D3D12Core.dll in
// .\D3D12\; the system's copy belongs to the OS runtime.
bool EnableDebugLayer();

// Routes D3D12 debug-layer warnings and errors into the log if the device
// provides an InfoQueue. Warn if it is missing after an explicit request.
void InstallDebugMessageSink(plume::RenderDevice* device, bool requested);

// With the debug layer on: keeps the device's debug interface across the
// release of every wrapper, so what is still alive afterwards -- a leak, by
// definition -- can be listed by name through the message sink. A no-op
// without the layer and on Vulkan.
class LiveObjectReport {
 public:
  LiveObjectReport() = default;
  ~LiveObjectReport();
  LiveObjectReport(const LiveObjectReport&) = delete;
  LiveObjectReport& operator=(const LiveObjectReport&) = delete;

  void Capture(plume::RenderDevice* device);
  // Logs the device's live objects (detail, internal ones ignored), then
  // releases the interface, which may be the device's last reference.
  void ReportAndRelease();

 private:
  void* debug_device_ = nullptr;
};

// plume::CreateD3D12Interface / CreateVulkanInterface. Plume declares neither
// in a header; consumers declare them.
std::unique_ptr<plume::RenderInterface> CreateInterface();

// On failure, returns null and fills failure with the native call's result and
// any debug-layer messages from that call.
std::unique_ptr<plume::RenderPipeline> CreateGraphicsPipeline(
    plume::RenderDevice& device, const plume::RenderGraphicsPipelineDesc& desc, std::string& failure);

// Plume's create* calls hand back a live wrapper around a null native object
// when the backend call failed (plume_d3d12.cpp D3D12Texture ctor prints
// "CreateResource failed" and returns). These say whether that happened.
// Objects that have no native object on a backend (a D3D12 view or sampler is a
// CPU-side description) are null-backed there only when the pointer is null.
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

struct QueryReadback {
  const uint64_t* values = nullptr;
  uint32_t error = 0;
};
// Read after the submission's fence. A failed D3D12 map returns its HRESULT.
QueryReadback ReadQueryResults(plume::RenderQueryPool& pool);

// Whether a descriptor set really got its descriptors. Plume's D3D12 set reports
// a full shader-visible heap only on stderr and keeps a zero-sized allocation
// (plume_d3d12.cpp D3D12DescriptorSet ctor), so the counts the set was built
// with are checked against what it holds.
bool DescriptorSetAllocated(const plume::RenderDescriptorSet* set, uint32_t view_count,
                            uint32_t sampler_count);

// Whether GPU timestamps can be written on the direct queue. Plume sets
// queryPools unconditionally (plume_vulkan.cpp, plume_d3d12.cpp); Vulkan only
// guarantees timestamps on every graphics queue with
// timestampComputeAndGraphics, and D3D12 needs the queue's timestamp
// frequency, which Plume leaves at 1 when GetTimestampFrequency fails.
bool TimestampsSupported(plume::RenderDevice* device);

// "D3D12 12_2" / "Vulkan 1.3.290": the version a driver bug report needs.
std::string DescribeDevice(plume::RenderDevice* device);

// The adapter's PCI ids, which Plume's device description does not carry: the ray tracing tier's table reads the device id (rt_tier.h). D3D12: DXGI's
// VendorId, DeviceId and Revision; Vulkan: the physical device's vendorID and deviceID (revision 0). All 0 when the backend cannot say.
struct AdapterIds {
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  uint32_t revision = 0;
};
AdapterIds QueryAdapterIds(plume::RenderDevice* device);

// What the renderer needs of the device that Plume does not check when it opens one, and that
// would otherwise fail later (a root signature or every pipeline refused, a black window), in
// plain words; empty when the device has it all or when this cannot tell. D3D12: shader model
// 6.0 (every shader is DXIL) and resource binding tier 2 (the texture table is one unbounded
// range of 32,768 views, which tier 1 caps at 128). Vulkan: 64-bit integers in shaders (the
// constant buffers' addresses), BC textures, updating the bindless sets after they are bound, and
// five bound descriptor sets. (Buffer device address and descriptor indexing are checked by
// Device::Open.) Device::Open calls it once the device exists; a problem there makes the backend
// count as not startable, so the other one is tried.
std::string RequirementProblem(plume::RenderDevice* device);

// One plain line for the log, written once when the device opens: the numbers a compatibility report
// needs and nothing else logs (D3D12: the highest shader model, the resource binding tier, wave
// operations, 16-bit shader operations, rasterizer ordered views, typed UAV loads of more formats;
// Vulkan: shaderInt64, buffer device address, the descriptor indexing features the bindless sets use,
// the bound set limit and BC texture support).
// These facts help explain adapter decisions in logs. The fields are empty when the device cannot report them.
std::string DescribeCapabilities(plume::RenderDevice* device);

// The adapter to ask Plume for when the user named none (mcla_gpu_adapter empty). D3D12: the
// one Windows' graphics setting for this exe names (Settings > System > Display > Graphics:
// power saving or high performance), else the first of Windows' high-performance order; software
// and remote adapters and adapters without Direct3D 12 at feature level 11_0 are skipped, and the
// choice is logged with its reason. Plume alone takes the adapter with the most dedicated video
// memory, so an integrated GPU can win and Windows' setting is ignored. Empty means no opinion
// and Plume picks as before: Vulkan, no IDXGIFactory6, no adapter found, or two adapters with
// the first one's name (Plume matches by name and cannot tell them apart).
std::string DefaultAdapterName();

// The adapter's local video memory in use and the OS budget for it. Both 0 when
// the backend cannot report them.
struct VideoMemory {
  uint64_t used = 0;
  uint64_t budget = 0;
};
VideoMemory QueryVideoMemory(plume::RenderDevice* device);

// Two single-sample render targets at the same allocation offset. Each texture owns a
// share of the allocation so normal FrameRing texture retirement also retires the memory.
struct AliasedTargets {
  std::unique_ptr<plume::RenderTexture> first;
  std::unique_ptr<plume::RenderTexture> second;
  uint64_t bytes = 0;
};
AliasedTargets CreateAliasedTargets(plume::RenderDevice* device,
                                    const plume::RenderTextureDesc& first,
                                    const plume::RenderTextureDesc& second);
void ActivateAliasedTarget(plume::RenderCommandList* list, plume::RenderTexture* texture);
bool SupportsPackedColourTarget(plume::RenderDevice* device);

// One plain line for the log, written once when the device opens: how the budget above is made on
// this adapter (a card with its own memory reads one heap or segment; an adapter that shares memory
// with the CPU reads all the memory the GPU can reach, held to a share of the RAM and floored; which
// heaps were counted), uma_budget.h.
std::string DescribeVideoMemory(plume::RenderDevice* device);

// What DeviceRemovedReason polls, made once after the device exists and given back to it before
// the device is destroyed. Vulkan: a fence nothing ever signals, whose status call answers
// VK_NOT_READY while the device is alive and VK_ERROR_DEVICE_LOST once it is gone (Plume's own
// calls get that answer too, but print it to stderr and return nothing the renderer can see).
// D3D12 needs no object: null, and nothing to destroy.
void* CreateLossProbe(plume::RenderDevice* device);
void DestroyLossProbe(plume::RenderDevice* device, void* probe);

// Refuses the driver's background work, which D3D12 runs on a thread of its own (the runtime's task thread, at
// idle priority: the driver's shader optimisation of the pipelines it was given). The runtime's last release of
// the device joins that thread, and work the driver has begun cannot be called off from here: the same call made
// at the release changed nothing, the device took about 8 s to release. So it is made once the device exists,
// by a run that is going to release the device (shutdown_rules.h ReleasesDeviceAtExit). Returns whether the
// backend has such work and the call was made; Vulkan has none.
bool StopBackgroundWork(plume::RenderDevice* device);

// The device-removed reason, or 0 while the device is alive. D3D12: the HRESULT of
// GetDeviceRemovedReason (a DXGI_ERROR_DEVICE_* code). Vulkan: the VkResult (-4,
// VK_ERROR_DEVICE_LOST) that the probe's status call returned; any other answer of that call is
// not a loss and gives 0. Cheap enough to ask after every submit and every wait. Any thread.
// device_fault_format.h RemovedReasonText prints either.
int64_t DeviceRemovedReason(plume::RenderDevice* device, void* probe);

// Opt in before creating the native device. Plume already enables the Vulkan
// fault extension where supported. On D3D12, returns whether DRED was enabled.
bool EnableCrashDiagnostics();
void NameCrashQueue(plume::RenderCommandQueue* queue);
void NameCrashList(plume::RenderCommandList* list, uint32_t slot, uint32_t batch);
void RecordCrashPass(plume::RenderCommandList* list, std::string_view label);
// Device-scoped D3D12 removal for the debug test. Vulkan has no equivalent.
bool ForceDeviceRemoval(plume::RenderDevice* device);

// Driver diagnostics from DRED or VK_EXT_device_fault. Call only after loss.
std::vector<std::string> DescribeDeviceFault(plume::RenderDevice* device);
#if defined(LARECOMP_GPU_HAS_D3D12)
namespace d3d12 {
void AppendDredPasses(plume::RenderDevice* device, uint32_t slot, const std::vector<std::string>& labels,
                      std::vector<std::string>& lines);
}
#endif

// How loss is detected and what diagnostics this session collects.
std::string DescribeLossReporting(plume::RenderDevice* device, void* probe, bool diagnostics);

// What the window's presentation reports about its own presents (gpu.h
// PresentObservation). D3D12: GetLastPresentCount, and GetFrameStatistics when
// that succeeds (it fails until a present has reached the screen). Vulkan has
// no such report: false, `out` untouched.
struct PresentStatistics {
  uint32_t present_count = 0;
  bool statistics = false;
  uint32_t on_screen_present = 0;
  uint32_t present_refresh = 0;
  uint32_t sync_refresh = 0;
  int64_t sync_qpc = 0;
};
bool QueryPresentStatistics(plume::RenderSwapChain* swap_chain, PresentStatistics& out);

// DXGI's non-blocking present and Vulkan's zero-timeout acquire for an unpaced chain.
PresentResult PresentD3D12Nowait(plume::RenderSwapChain* swap_chain);
AcquireResult TryAcquireVulkanImage(plume::RenderSwapChain* swap_chain,
                                    plume::RenderCommandSemaphore* signal, uint32_t* image);

// Vulkan hands out the same native queue twice when a family has only one (RADV's graphics family):
// whether `present_queue` is that of `render_queue`. False on D3D12 and Metal.
bool SharesNativeQueue(const plume::RenderCommandQueue* render_queue,
                       const plume::RenderCommandQueue* present_queue);
// For testing that case on a card that has two: `present_queue` takes the render queue's native
// queue. Vulkan only; does nothing elsewhere.
void ShareNativeQueue(plume::RenderCommandQueue* render_queue,
                      plume::RenderCommandQueue* present_queue);

// Compare the existing buffers with what Plume would make on resize. Creation-only changes
// (such as HDR or the present queue) go through SwapChain::RecreateOn separately.
bool NeedsSwapChainResize(const plume::RenderSwapChain& swap_chain, bool needs_recovery);

// The PCI vendor id (0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel) of the GPU the renderer will use, as
// DXGI lists it, for the adapter named `preferred_adapter` (mcla_gpu_adapter; empty: Windows' choice
// as DefaultAdapterName makes it, else Plume's). 0 when it cannot be told (no DXGI, no adapter).
// Asked before the device exists: Streamline is only started for an NVIDIA GPU on Vulkan.
uint32_t RenderingAdapterVendor(const std::string& preferred_adapter);

// --- a runtime that records its own work next to Plume's (FidelityFX, temporal_ffx.h) ---------
// Plume's lists are live recordings; a runtime writes into the same native list, with native
// resources, so these four give it the handles, and the last one tells Plume that the list's cached
// state is stale afterwards.

// The objects a runtime creates its context on.
struct NativeDevice {
  void* device = nullptr;                // D3D12: ID3D12Device*; Vulkan: VkDevice
  void* physical_device = nullptr;       // Vulkan: VkPhysicalDevice
  void* get_device_proc_addr = nullptr;  // Vulkan: PFN_vkGetDeviceProcAddr
  void* instance = nullptr;              // Vulkan: VkInstance
  void* get_instance_proc_addr = nullptr;  // Vulkan: PFN_vkGetInstanceProcAddr
  uint64_t adapter_luid = 0;             // Win32 adapter LUID (LowPart | HighPart << 32), if known
};
NativeDevice NativeDeviceOf(plume::RenderDevice* device);

// D3D12: the ID3D12GraphicsCommandList*; Vulkan: the VkCommandBuffer. Null when `list` is null.
void* NativeListHandle(plume::RenderCommandList* list);

// A compute-written buffer of three group dimensions, consumed after the
// caller has bound the compute pipeline and its descriptor sets.
class IndirectCompute {
 public:
  virtual ~IndirectCompute() = default;
  virtual plume::RenderBuffer* arguments() const = 0;
  virtual void Dispatch(plume::RenderCommandList& list) const = 0;
};
std::unique_ptr<IndirectCompute> CreateIndirectCompute(plume::RenderDevice* device);

// D3D12: the ID3D12Resource*; Vulkan: the VkImage (a handle in a pointer, 64-bit builds).
void* NativeTextureHandle(const plume::RenderTexture* texture);

// What a runtime that wants every property of an image given (Streamline: Vulkan cannot be asked
// for them) needs of a texture Plume made, with the state the image is in when the runtime gets it.
enum class ImageUse : uint8_t {
  kComputeRead,  // shader-readable at the compute stage: D3D12 NON_PIXEL_SHADER_RESOURCE, Vulkan
                 // SHADER_READ_ONLY_OPTIMAL
  kStorage,      // written by a compute shader: D3D12 UNORDERED_ACCESS, Vulkan GENERAL
};
struct NativeImage {
  void* resource = nullptr;     // as NativeTextureHandle; null when the texture has no native object
  void* view = nullptr;         // Vulkan: Plume's whole-image VkImageView (null on D3D12)
  void* memory = nullptr;       // Vulkan: the VkDeviceMemory the image lives in (null when none)
  uint32_t native_format = 0;   // Vulkan: VkFormat
  uint32_t state = 0;           // D3D12: D3D12_RESOURCE_STATES; Vulkan: VkImageLayout
  uint32_t usage = 0;           // Vulkan: VkImageUsageFlags the image was made with
  uint32_t create_flags = 0;    // Vulkan: VkImageCreateFlags
  uint32_t mip_levels = 1;
  uint32_t array_layers = 1;
  bool complete = false;        // every field this API needs is known (a Plume without the Vulkan
                                // image usage fields never is, and Streamline is not used then)
};
NativeImage NativeImageOf(const plume::RenderTexture* texture, ImageUse use);

// D3D12: swap chains are made by the DXGI factory of Plume's interface. NVIDIA Streamline's DLSS frame
// generation needs the chain made through its own proxy of that factory (a manual hooking
// integration "recreates the swap chain" through the proxy when frame generation goes on). For the
// life of the scope `wrap` (dlss::UpgradeFactory) has turned the factory into its wrapper, and the
// chain made in it is the wrapper's; the destructor puts Plume's own back and releases the wrapper.
// Does nothing (wrapped() false) on Vulkan, whose chains are made through Streamline's functions when
// the interposer is loaded, and when `wrap` is null or says no. Render thread, with no swap chain
// call in flight.
class SwapChainFactoryScope {
 public:
  SwapChainFactoryScope(plume::RenderDevice* device, bool (*wrap)(void** factory));
  ~SwapChainFactoryScope();
  SwapChainFactoryScope(const SwapChainFactoryScope&) = delete;
  SwapChainFactoryScope& operator=(const SwapChainFactoryScope&) = delete;
  bool wrapped() const { return wrapper_ != nullptr; }

 private:
  plume::RenderDevice* device_ = nullptr;
  void* original_ = nullptr;
  void* wrapper_ = nullptr;
};

// After a runtime recorded work into `list` (outside any render pass, no framebuffer bound): what
// Plume remembers of the list's state is forgotten, so the next call sets it again. D3D12: the
// descriptor heaps, the pipeline layouts, the active pipeline and the topology (a runtime sets its
// own heaps, root signature and pipeline state); the stencil reference and the depth bias stay
// (a compute dispatch leaves them). Vulkan: the pipeline layouts.
// CHECK: that FidelityFX's D3D12 and Vulkan dispatches change nothing else Plume caches (the sample
// positions, the viewport and scissor are not touched by a compute dispatch); the debug layer and
// Vulkan validation over the first frames with it settle it.
void InvalidateAfterExternalWork(plume::RenderCommandList* list);

// Vulkan: a swap chain image the renderer just acquired is taken as holding nothing to keep, so
// Plume's first barrier on it starts from UNDEFINED, not from the PRESENT_SRC_KHR it left it in.
// NVIDIA Streamline's frame generation hands the app its own fake swap chain images and leaves them
// in GENERAL after its use, and a barrier that says PRESENT_SRC_KHR over that is a validation error
// (the Vulkan layout diagnostic is VUID-vkCmdDraw-None-09600). Only
// for a frame that draws the whole image (the present pass clears and covers all of it). Nothing on
// D3D12, whose back buffers Streamline gives back in the present state.
void ForgetImageContents(plume::RenderTexture* texture);

// Whether this device can run a compute temporal upscaler (FidelityFX), checked without loading it.
// `reason` is one plain sentence when not; `detail` is what was read, for the log.
struct UpscalerSupport {
  bool ok = false;
  std::string reason;
  std::string detail;
};
UpscalerSupport QueryUpscalerSupport(plume::RenderDevice* device);

// The wave (subgroup) operations a compute shader can use on this device, which Plume's capabilities do not carry. The ray traced car effects' shaders
// use three kinds (car_rt_scene_rules.h WaveProblem): WaveIsFirstLane (`basic`), WaveActiveCountBits (`ballot`) and WaveActiveSum (`arithmetic`), all in compute.
// Vulkan: VkPhysicalDeviceSubgroupProperties (core in 1.1; the instance asks for 1.2), supportedOperations BASIC / BALLOT / ARITHMETIC and supportedStages COMPUTE.
// D3D12: D3D12_FEATURE_DATA_D3D12_OPTIONS1::WaveOps, which covers the three and every shader stage. `known` is false when the backend could not ask
// (no device, a failed query): the decision then does not turn the device away, as RequirementProblem does not.
struct WaveOps {
  bool known = false;
  bool basic = false;
  bool ballot = false;
  bool arithmetic = false;
  bool in_compute = false;
};
WaveOps QueryWaveOps(plume::RenderDevice* device);

}  // namespace backend

}  // namespace mcla::gpu

// MCLA GPU renderer -- the swap chain. See swap_chain.h.

#include "swap_chain.h"
#include "performance_card.h"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <string>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "device.h"
#include "frame.h"
#include "fg_xess_status.h"
#include "xess_sr_policy.h"
#include "latency.h"
#include "swap_chain_rules.h"
#include "settings/larecomp_settings.h"
#include "thread_load.h"

#if defined(_WIN32)
#include <chrono>
#include <cstring>
#include <dxgi1_2.h>
#include <wrl/client.h>
#endif

#if defined(LARECOMP_GPU_HAS_D3D12)
#include <plume_d3d12.h>
#include "settings/larecomp_settings.h"
#endif
#if defined(LARECOMP_GPU_HAS_VULKAN)
#include <plume_vulkan.h>
#endif
#if defined(PLUME_SDL_VULKAN_ENABLED) && !defined(_WIN32)
#include <SDL3/SDL_video.h>
#endif
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
#include "fg_xess_present_capture.h"
#include "fg_xess_frame_inputs.h"
#include "fg_xess_multiplier.h"
#include "fg_xess_present_status.h"
#include "fg_xess_probe.h"
#include "fg_xess_sdk_tags.h"
#include "latency_backend.h"
#include "xess_api.h"
#include "xess_loader.h"
#endif

namespace mcla::gpu {

namespace {

XessFgStatus g_xess_fg_status;

bool CanResizeInPlace(const plume::RenderSwapChain& chain) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    // A chain with missing native buffers must use the lost-chain retry.
    const auto& dxgi = static_cast<const plume::D3D12SwapChain&>(chain);
    return dxgi.d3d && dxgi.textures.size() == dxgi.getTextureCount() &&
           std::all_of(dxgi.textures.begin(), dxgi.textures.end(),
                       [](const auto& texture) { return texture.d3d != nullptr; });
  }
#else
  (void)chain;
#endif
  return true;
}

// Plume makes a Vulkan chain object even when its constructor returned early, so a non-null chain is not
// yet a usable one (swap_chain_rules.h). The surface is null when the window system gave none; the picked
// format is still undefined when the constructor stopped after making the surface.
bool ChainIsUnusable(const plume::RenderSwapChain& chain) {
#if defined(LARECOMP_GPU_HAS_VULKAN)
  const bool vulkan = ActiveBackend() == Backend::kVulkan;
  if (!vulkan) return SwapChainUnusable(false, false, false);
  const auto& vk = static_cast<const plume::VulkanSwapChain&>(chain);
  return SwapChainUnusable(true, vk.surface == VK_NULL_HANDLE,
                           vk.pickedSurfaceFormat.format == VK_FORMAT_UNDEFINED);
#else
  (void)chain;
  return SwapChainUnusable(false, false, false);
#endif
}

// What the window system is, for the line that says a window has no Vulkan surface.
std::string WindowSystemName() {
#if defined(PLUME_SDL_VULKAN_ENABLED) && !defined(_WIN32)
  const char* driver = SDL_GetCurrentVideoDriver();
  return std::format("SDL video driver {}", driver && *driver ? driver : "(none)");
#elif defined(_WIN32)
  return "Windows window";
#else
  return "this platform's window";
#endif
}

bool HasBackBuffer(const plume::RenderTexture* texture) {
  if (backend::IsNullBacked(texture)) {
    return false;
  }
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == Backend::kVulkan) {
    // The framebuffer constructor consumes the view even if its creation failed.
    return static_cast<const plume::VulkanTexture*>(texture)->imageView != VK_NULL_HANDLE;
  }
#endif
  return true;
}

bool HasRenderSemaphore(const plume::RenderCommandSemaphore* semaphore) {
  if (!semaphore) {
    return false;
  }
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    return static_cast<const plume::D3D12CommandSemaphore*>(semaphore)->d3d != nullptr;
  }
#endif
#if defined(LARECOMP_GPU_HAS_VULKAN)
  return static_cast<const plume::VulkanCommandSemaphore*>(semaphore)->vk != VK_NULL_HANDLE;
#elif defined(LARECOMP_GPU_HAS_METAL)
  return true;
#else
  return false;
#endif
}

}  // namespace

#if defined(_WIN32)
namespace {

using Microsoft::WRL::ComPtr;

#if defined(LARECOMP_GPU_HAS_D3D12)
plume::D3D12SwapChainCreateResult CreateTestSwapChain(
    void*, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIFactory4* factory,
    ID3D12CommandQueue* queue) {
  ComPtr<IDXGISwapChain1> chain;
  const HRESULT created = factory->CreateSwapChainForHwnd(queue, window, &desc, fullscreen,
                                                          nullptr, &chain);
  if (FAILED(created)) {
    return {created};
  }
  ComPtr<IDXGISwapChain3> chain3;
  const HRESULT queried = chain.As(&chain3);
  if (FAILED(queried)) {
    return {queried};
  }
  return {queried, chain3.Detach(), true, true};
}
#endif

uint64_t FindOutputLuid(IDXGIFactory1& factory, HMONITOR monitor) {
  uint64_t owner = 0;
  for (UINT a = 0;; ++a) {
    ComPtr<IDXGIAdapter1> adapter;
    const HRESULT enumerated = factory.EnumAdapters1(a, &adapter);
    if (enumerated == DXGI_ERROR_NOT_FOUND) {
      return owner;
    }
    if (FAILED(enumerated) || !adapter) {
      return 0;
    }
    for (UINT o = 0;; ++o) {
      ComPtr<IDXGIOutput> output;
      const HRESULT found = adapter->EnumOutputs(o, &output);
      if (found == DXGI_ERROR_NOT_FOUND) {
        break;
      }
      if (FAILED(found) || !output) {
        return 0;
      }
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop || desc.Monitor != monitor) {
        continue;
      }
      DXGI_ADAPTER_DESC1 adapter_desc{};
      if (FAILED(adapter->GetDesc1(&adapter_desc))) {
        return 0;
      }
      uint64_t luid = 0;
      static_assert(sizeof(luid) == sizeof(adapter_desc.AdapterLuid));
      std::memcpy(&luid, &adapter_desc.AdapterLuid, sizeof(luid));
      if (owner && owner != luid) {
        return 0;  // Ambiguous output ownership.
      }
      owner = luid;
      break;
    }
  }
}

}  // namespace

struct SwapChain::DisplayProbe {
  using Clock = std::chrono::steady_clock;
  Clock::time_point next_poll = Clock::time_point::min();
  ComPtr<IDXGIFactory1> factory;
  HMONITOR monitor = nullptr;
  uint64_t render_luid = 0;
  uint64_t output_luid = 0;
};
#endif

XessFgAvailability GetXessFrameGenerationAvailability() {
#if !defined(_WIN32)
  return {XessFgReason::kWindows};
#else
  if (ActiveBackend() != Backend::kD3D12) return {XessFgReason::kD3d12};
#if !defined(LARECOMP_XESS_ENABLED) || !defined(LARECOMP_GPU_HAS_D3D12)
  return {XessFgReason::kFiles};
#else
  return g_xess_fg_status.Read();
#endif
#endif
}

void ReportXessProxyFailure(XessProxyFailure failure, bool device_lost) {
  g_xess_fg_status.RefuseFailure(failure, device_lost);
}
void ClearXessProxyFailure() { g_xess_fg_status.ClearAttempt(); }

struct SwapChain::XessProxy {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  const xess::FgApi& api;
  Device& device;
  std::shared_ptr<latency::XellReducer> xell;
  xefg_swapchain_handle_t context = nullptr;
  XessFgSubmission submission;
  XessFgMultiplier multiplier;
  uint32_t device_limit = 0;
  XessFgPresentStats present_stats;
  int last_warning = 0;
  bool failed = false;
  ComPtr<IDXGIFactory4> capture_factory;

  static bool Check(const char* step, xefg_swapchain_result_t result, bool required = true) {
    if (result == XEFG_SWAPCHAIN_RESULT_SUCCESS) return true;
    if (required) {
      const auto reason = result == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DEVICE ? XessFgReason::kDevice
          : result == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DRIVER ? XessFgReason::kDriver
          : result == XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE_OUT_OF_MEMORY ? XessFgReason::kMemory
          : XessFgReason::kFailed;
      g_xess_fg_status.Set(reason);
    }
    REXLOG_WARN("[gpu] XeSS FG: {} failed ({})", step, int(result));
    return false;
  }

  static void Probe(Device& device) {
    g_xess_fg_status.SetProbe(XessFgReason::kProbing);
    if (device.CheckLost("before XeSS FG probe")) {
      g_xess_fg_status.Set(XessFgReason::kDeviceLost);
      return;
    }
    const auto* api = xess::GetFgApi();
    const auto* ll = xess::GetLlApi();
    if (!api || !ll) {
      const auto verdict = xess::StartupStatus()[api ? 1 : 2].verdict;
      const bool files = verdict == xess::Verdict::kMissing || verdict == xess::Verdict::kWrongFile ||
                         verdict == xess::Verdict::kWrongVersion;
      g_xess_fg_status.Set(files ? XessFgReason::kFiles : api ? XessFgReason::kLatency : XessFgReason::kFailed);
      return;
    }
    auto* native = static_cast<ID3D12Device*>(backend::NativeDeviceOf(device.device()).device);
    if (!native) { g_xess_fg_status.Set(XessFgReason::kFailed); return; }
    const auto result = [&](const char* name, xefg_swapchain_result_t code) {
      if (int(code) > 0) {
        REXLOG_WARN("[gpu] XeSS FG: {} warning ({})", name, int(code));
        return XessFgReason::kReady;
      }
      return Check(name, code) ? XessFgReason::kReady : g_xess_fg_status.Read().reason;
    };
    const auto probed = ProbeXessFg<xefg_swapchain_handle_t>(
        [&](auto& context) { return result("probe context", api->xefgSwapChainD3D12CreateContext(native, &context)); },
        [&](auto context, uint32_t& maximum) {
          xefg_swapchain_properties_t properties{};
          const auto reason = result("probe properties", api->xefgSwapChainGetProperties(context, &properties));
          maximum = properties.maxSupportedInterpolations;
          return reason;
        },
        [&](auto context) { return result("destroy probe", api->xefgSwapChainDestroy(context)); },
        [&] { return device.CheckLost("XeSS FG probe"); });
    g_xess_fg_status.SetProbe(probed.reason, probed.device_max, probed.maximum);
    REXLOG_INFO("[gpu] XeSS FG: capability probe {}, maximum {}x",
                probed.reason == XessFgReason::kReady ? "ready" : XessFgReasonText(probed.reason), probed.maximum);
  }

  void Warn(xefg_swapchain_result_t result) {
    if (int(result) > 0 && int(result) != last_warning) {
      last_warning = int(result);
      REXLOG_WARN("[gpu] XeSS FG: SDK warning {}; presenting the rendered frame", last_warning);
    }
  }

  bool ApplyMultiplier(int requested) {
    const auto old_request = multiplier.requested();
    const auto result = multiplier.Apply(requested, device.CheckLost("before XeSS count change"), [&](uint32_t count) {
      return Check("set interpolated frames", api.xefgSwapChainSetNumInterpolatedFrames(context, count)) &&
             !device.CheckLost("after XeSS count change");
    });
    if (result == XessFgMultiplier::Result::kFailed || result == XessFgMultiplier::Result::kUnavailable) {
      failed = true;
      if (g_xess_fg_status.Read().reason == XessFgReason::kProbing ||
          g_xess_fg_status.Read().reason == XessFgReason::kReady) {
        g_xess_fg_status.Set(device.IsLost() ? XessFgReason::kDeviceLost : XessFgReason::kFailed);
      }
      REXLOG_WARN("[gpu] XeSS FG: multiplier unavailable; presenting without generation");
      return false;
    }
    if (result == XessFgMultiplier::Result::kApplied || old_request != multiplier.requested()) {
      REXLOG_INFO("[gpu] XeSS FG: requested {}x, active {}x, maximum {}x{}", multiplier.requested(),
                  multiplier.effective(), multiplier.maximum(), multiplier.limited() ? " (limited by device or driver)" : "");
    }
    return true;
  }

  static bool Release(std::unique_ptr<XessProxy>& proxy) {
    if (proxy && proxy->context) {
      g_xess_fg_status.ClearEffective();
      REXLOG_INFO("[gpu] XeSS FG: presented {} real and {} generated frames, {} skipped (last {}), {} status failures",
                  proxy->present_stats.real, proxy->present_stats.generated, proxy->present_stats.skipped,
                  proxy->present_stats.last_skip, proxy->present_stats.status_failures);
      if (!latency::XellProxyCallsRetired()) {
        REXLOG_WARN("[gpu] XeSS FG: retaining the proxy while a XeLL call is in flight");
        (void)proxy.release();
        return false;
      }
      if (proxy->device.CheckLost("before XeSS proxy teardown") ||
          !Check("destroy", proxy->api.xefgSwapChainDestroy(proxy->context))) {
        // The SDK can still need XeLL and the device after a lost device or failed destroy.
        (void)proxy.release();
        return false;
      } else {
        REXLOG_INFO("[gpu] XeSS FG: context released before XeLL");
      }
    }
    proxy.reset();
    return true;
  }

  static std::unique_ptr<XessProxy> Prepare(Device& device,
                                           std::shared_ptr<latency::XellReducer> xell) {
    g_xess_fg_status.Set(XessFgReason::kProbing);
    const auto* api = xess::GetFgApi();
    if (!api || !xell || !xell->Context()) {
      const auto verdict = xess::StartupStatus()[2].verdict;
      const bool files = verdict == xess::Verdict::kMissing || verdict == xess::Verdict::kWrongFile ||
                         verdict == xess::Verdict::kWrongVersion;
      g_xess_fg_status.Set(!api ? (files ? XessFgReason::kFiles : XessFgReason::kFailed)
                                : XessFgReason::kLatency);
      REXLOG_WARN("[gpu] XeSS FG: the frame generation or XeLL runtime is unavailable");
      return {};
    }
    auto proxy = std::make_unique<XessProxy>(*api, device, std::move(xell));
    auto* native = static_cast<ID3D12Device*>(backend::NativeDeviceOf(device.device()).device);
    xefg_swapchain_properties_t properties{};
    if (Check("create context", api->xefgSwapChainD3D12CreateContext(native, &proxy->context)) &&
        proxy->context &&
        !device.CheckLost("XeSS context creation") &&
        Check("register logging", api->xefgSwapChainSetLoggingCallback(
            proxy->context, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING,
            [](const char* message, xefg_swapchain_logging_level_t, void*) {
              REXLOG_WARN("[gpu] XeSS FG: {}", message);
            }, nullptr)) &&
        Check("attach XeLL", api->xefgSwapChainSetLatencyReduction(proxy->context, proxy->xell->Context())) &&
        !device.CheckLost("XeSS latency attachment") &&
        Check("query properties", api->xefgSwapChainGetProperties(proxy->context, &properties)) &&
        !device.CheckLost("XeSS context properties") &&
        properties.maxSupportedInterpolations) {
      proxy->device_limit = properties.maxSupportedInterpolations;
      REXLOG_INFO("[gpu] XeSS FG: supports up to {} interpolations", properties.maxSupportedInterpolations);
      return proxy;
    }
    if (g_xess_fg_status.Read().reason == XessFgReason::kProbing) {
      g_xess_fg_status.Set(device.IsLost() ? XessFgReason::kDeviceLost : XessFgReason::kDevice);
    }
    Release(proxy);
    return {};
  }

  static plume::D3D12SwapChainCreateResult Create(
      void* data, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc,
      const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIFactory4* factory,
      ID3D12CommandQueue* queue) {
    if (larecomp::settings::debug_menu.Get() && larecomp::settings::mcla_test_xess_proxy_refusal.Get()) {
      REXLOG_INFO("[gpu] XeSS FG: the test declined the proxy after releasing the old swap chain");
      return {};
    }
    auto& proxy = *static_cast<XessProxy*>(data);
    auto& api = proxy.api;
    xefg_swapchain_d3d12_init_params_t params{};
    params.initFlags = XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;
    params.maxInterpolatedFrames = XEFG_SWAPCHAIN_USE_MAX_SUPPORTED_INTERPOLATED_FRAMES;
    params.creationNodeMask = params.visibleNodeMask = 1;
    params.uiMode = XEFG_SWAPCHAIN_UI_MODE_AUTO;
    xefg_swapchain_properties_t properties{};
    if (!Check("query swap chain requirements", api.xefgSwapChainD3D12GetProperties(
              proxy.context, &params, desc.Width, desc.Height, desc.Format, &properties)) ||
        proxy.device.CheckLost("XeSS swap chain requirements")) return {};
    const auto memory = proxy.device.QueryVideoMemory();
    const auto required = properties.tempBufferHeapSize + properties.tempTextureHeapSize +
                          properties.constantBufferSize;
    if (memory.budget && required > memory.budget - std::min(memory.used, memory.budget)) {
      g_xess_fg_status.Set(XessFgReason::kMemory);
      REXLOG_WARN("[gpu] XeSS FG: insufficient local video memory for the proxy");
      return {};
    }
    ComPtr<IDXGISwapChain4> chain;
    const bool capture = larecomp::settings::debug_menu.Get() &&
                         larecomp::settings::mcla_test_xess_present_capture.Get();
    if (capture) {
      auto readback = std::make_shared<fg_capture::Readback>(
          queue, std::filesystem::u8path(larecomp::settings::mcla_director_root.Get()),
          [](const std::string& reason) { REXLOG_WARN("[gpu] XeSS FG: present capture: {}", reason); });
      proxy.capture_factory.Attach(new fg_capture::Factory(factory, [readback](IDXGISwapChain4* native) {
        readback->Record(native);
      }));
      REXLOG_INFO("[gpu] XeSS FG: native present capture is ready");
    }
    // The SDK starts disabled. Plume takes exactly the reference returned here.
    if (!Check("initialize proxy", api.xefgSwapChainD3D12InitFromSwapChainDesc(
              proxy.context, window, &desc, fullscreen, queue,
              capture ? proxy.capture_factory.Get() : factory, &params)) ||
        proxy.device.CheckLost("XeSS swap chain initialization") ||
        !Check("enable UI composition", api.xefgSwapChainSetUiCompositionState(
              proxy.context, XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED)) ||
        proxy.device.CheckLost("XeSS UI composition") ||
        !Check("get proxy", api.xefgSwapChainD3D12GetSwapChainPtr(proxy.context, IID_PPV_ARGS(&chain))) ||
        !chain || proxy.device.CheckLost("XeSS proxy acquisition")) return {};
    xefg_swapchain_d3d12_init_params_t actual{};
    if (!Check("query initialization", api.xefgSwapChainD3D12GetInitializationParameters(proxy.context, &actual)) ||
        proxy.device.CheckLost("XeSS initialization parameters")) return {};
    REXLOG_INFO("[gpu] XeSS FG: device maximum {} interpolations, initialized maximum {}",
                proxy.device_limit, actual.maxInterpolatedFrames);
    proxy.multiplier.SetLimits(proxy.device_limit, actual.maxInterpolatedFrames);
    if (!proxy.ApplyMultiplier(larecomp::settings::mcla_gpu_frame_generation_multiplier.Get())) return {};
    if (capture || (larecomp::settings::debug_menu.Get() && std::getenv("LARECOMP_XESS_FG_MARK_GENERATED"))) {
      if (Check("mark generated frames", api.xefgSwapChainEnableDebugFeature(
              proxy.context, XEFG_SWAPCHAIN_DEBUG_FEATURE_TAG_INTERPOLATED_FRAMES, 1, nullptr), false)) {
        REXLOG_INFO("[gpu] XeSS FG: generated-frame marks enabled");
      }
    }
    g_xess_fg_status.Set(XessFgReason::kReady, uint8_t(std::min(proxy.device_limit, 3u) + 1u),
                         uint8_t(proxy.multiplier.maximum()), uint8_t(proxy.multiplier.effective()));
    return {S_OK, chain.Detach(), false, false};
  }
#endif
};

void SwapChain::ProbeXessHeadless(Device& device) {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  XessProxy::Probe(device);
#else
  (void)device;
  g_xess_fg_status.SetProbe(XessFgReason::kFiles);
#endif
}

uint32_t SwapChain::XessConfiguredMultiplier() const {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  return xess_proxy_ ? xess_proxy_->multiplier.effective() : 0;
#else
  return 0;
#endif
}

bool SwapChain::XessMultiplierNeedsChange(int requested) const {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  return xess_proxy_ && xess_proxy_->multiplier.NeedsChange(requested);
#else
  (void)requested; return false;
#endif
}

bool SwapChain::UpdateXessMultiplier(int requested) {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  if (!xess_proxy_) return false;
  if (xess_proxy_->multiplier.NeedsChange(requested) && !BeforeXessPresent({}, false)) return false;
  const auto previous = xess_proxy_->multiplier.effective();
  if (!xess_proxy_->ApplyMultiplier(requested)) return false;
  if (previous != xess_proxy_->multiplier.effective()) {
    g_xess_fg_status.Set(XessFgReason::kReady, uint8_t(std::min(xess_proxy_->device_limit, 3u) + 1u),
                         uint8_t(xess_proxy_->multiplier.maximum()), uint8_t(xess_proxy_->multiplier.effective()));
  }
  return true;
#else
  (void)requested; return false;
#endif
}

void SwapChain::TagXessFrame(plume::RenderCommandList* list, const XessFrameInputs& inputs,
                             const latency::FrameId& id) {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  if (!xess_proxy_ || device_->CheckLost("before XeSS frame tags")) return;
  const auto& source = inputs.current();
  XessFgSdkFrame frame;
  frame.view = source.view;
  frame.projection = source.projection;
  frame.jitter = {source.jitter[0], source.jitter[1]};
  frame.render = {source.geometry.render.width, source.geometry.render.height};
  frame.region = source.geometry.region;
  frame.reset = source.reset || xess_proxy_->multiplier.reset_required();
  const auto resource = [](const HostImage* image) -> ID3D12Resource* {
    return image ? static_cast<ID3D12Resource*>(backend::NativeTextureHandle(image->texture.get())) : nullptr;
  };
  frame.depth = resource(source.depth); frame.motion = resource(source.motion);
  frame.hudless = resource(source.hudless); frame.ui = resource(source.ui);
  auto& proxy = *xess_proxy_;
  XessFgSdkTags tags(proxy.api, proxy.context,
                     static_cast<ID3D12CommandList*>(backend::NativeListHandle(list)), frame,
                     [this] { return !device_->CheckLost("XeSS frame tag"); });
  const bool complete = !proxy.failed && frame.depth && frame.motion && frame.hudless && frame.ui &&
                        latency::XellOwnsPacing() && latency::XellFgHandoverReady();
  proxy.submission.Prepare(id, complete, tags, proxy.multiplier.reset_token());
  proxy.Warn(tags.warning_result());
  if (id && complete) backend::InvalidateAfterExternalWork(list);
  if (proxy.submission.failed() && !device_->IsLost()) XessProxy::Check("tag frame", tags.last_result());
#else
  (void)list; (void)inputs; (void)id;
#endif
}

bool SwapChain::BeforeXessPresent(const latency::FrameId& id, bool latency_ready) {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  if (!xess_proxy_) return true;
  auto& proxy = *xess_proxy_;
  if (device_->CheckLost("before XeSS present")) {
    g_xess_fg_status.Set(XessFgReason::kDeviceLost);
    proxy.submission.DeviceLost(); return false;
  }
  XessFgSdkFrame empty;
  XessFgSdkTags tags(proxy.api, proxy.context, nullptr, empty,
                     [this] { return !device_->CheckLost("XeSS present"); });
  proxy.submission.BeforePresent(id, latency_ready && !proxy.failed, tags);
  g_xess_fg_status.SetRunning(proxy.submission.enabled() && !proxy.failed);
  proxy.Warn(tags.warning_result());
  if (proxy.submission.failed() || proxy.failed) {
    if (!device_->IsLost()) XessProxy::Check("prepare present", tags.last_result());
    if (g_xess_fg_status.Read().reason == XessFgReason::kReady) {
      g_xess_fg_status.Set(device_->IsLost() ? XessFgReason::kDeviceLost : XessFgReason::kFailed);
    }
    return false;
  }
#else
  (void)id; (void)latency_ready;
#endif
  return true;
}

void SwapChain::AfterXessPresent() {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  if (!xess_proxy_ || !xess_proxy_->submission.enabled() || device_->CheckLost("after XeSS present")) return;
  auto& proxy = *xess_proxy_;
  xefg_swapchain_present_status_t status{};
  const bool queried = proxy.api.xefgSwapChainGetLastPresentStatus(proxy.context, &status) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
  const bool failed = proxy.present_stats.Observe(proxy.multiplier, proxy.submission.TakePresentReset(), queried,
                                                  status.framesPresented, int(status.frameGenResult));
  if (failed && !proxy.failed) {
    proxy.failed = true;
    g_xess_fg_status.Set(XessFgReason::kFailed);
    REXLOG_WARN("[gpu] XeSS FG: interpolation failed ({})", proxy.present_stats.last_skip);
  }
#endif
}

SwapChain::SwapChain() = default;

SwapChain::~SwapChain() {
  Shutdown();
}

bool SwapChain::Initialize(Device& device, plume::RenderWindow window, const Options& options) {
  if (swap_chain_) {
    return true;
  }
  g_xess_fg_status.Set(XessFgReason::kUnknown);
  device_ = &device;
  window_ = window;
  vsync_ = options.vsync;
  test_d3d12_latency_one_ = options.test_d3d12_latency_one && ActiveBackend() == Backend::kD3D12;
  present_wait_ = options.present_wait && device.capabilities().presentWait;
  if (options.present_wait && !present_wait_) {
    REXLOG_WARN("[gpu] present wait requested but {} does not support it; vsync paces presents",
                device.backend_info());
  }
  if (!MakeChain(options.output)) {
    device_ = nullptr;
    return false;
  }
#if defined(_WIN32)
  display_probe_ = std::make_unique<DisplayProbe>();
  display_probe_->render_luid = backend::NativeDeviceOf(device.device()).adapter_luid;
  RefreshPresentTopology();
#endif
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  // Initialization precedes the render thread, so this probe cannot overlap a proxy context.
  if (ActiveBackend() == Backend::kD3D12 && !xess_proxy_ &&
      !SkipAutomaticXess(larecomp::settings::debug_menu.Get(), larecomp::settings::mcla_test_skip_xess_defaults.Get()))
    XessProxy::Probe(device);
  if (device.IsLost()) return false;
#endif
  return true;
}

void SwapChain::RefreshPresentTopology() {
#if defined(_WIN32)
  if (!display_probe_) {
    return;
  }
  auto& probe = *display_probe_;
  const auto now = DisplayProbe::Clock::now();
  if (now < probe.next_poll) {
    return;
  }
  const bool first = probe.next_poll == DisplayProbe::Clock::time_point::min();
  probe.next_poll = now + std::chrono::seconds(1);
  //
  const HMONITOR monitor = window_ ? MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST) : nullptr;
  if (probe.render_luid && monitor) {
    const bool refresh_factory = !probe.factory || !probe.factory->IsCurrent();
    if (refresh_factory || monitor != probe.monitor) ++display_revision_;
    if (refresh_factory &&
        FAILED(CreateDXGIFactory1(IID_PPV_ARGS(probe.factory.ReleaseAndGetAddressOf())))) {
      probe.factory.Reset();
    }
    if (refresh_factory || monitor != probe.monitor || !probe.output_luid) {
      probe.output_luid = probe.factory ? FindOutputLuid(*probe.factory.Get(), monitor) : 0;
    }
  } else {
    probe.output_luid = 0;
  }
  probe.monitor = monitor;
  const auto topology = ClassifyPresentTopology(probe.render_luid, probe.output_luid);
  if (topology != present_topology_) ++display_revision_;
  if (first || topology != present_topology_) {
    const char* name = topology == PresentTopology::kCrossAdapter ? "cross-adapter"
                       : topology == PresentTopology::kSameAdapter ? "same-adapter" : "unknown";
    REXLOG_INFO("[gpu] present topology: {} (render LUID {:#x}, output LUID {:#x})",
                name, probe.render_luid, probe.output_luid);
  }
  present_topology_ = topology;
#endif
}

plume::RenderCommandQueue* SwapChain::Queue() const {
  return queue_ ? queue_ : device_->queue();
}

bool SwapChain::MakeChain(PresentOutput output) {
  if (device_->IsLost()) return false;
  ++display_revision_;
  recovery_requested_.store(false, std::memory_order_release);
  format_ = kSdrFormat;
  output_ = PresentOutput::kSdr;
  // NVIDIA Streamline's proxy factory, while DLSS frame generation is on (D3D12): the chains made in
  // this call are its own. The frame latency is then the number of buffers: its pacer presents the
  // generated frames behind the game's, and the guide asks for room for them ("raising the limit to
  // the internal back-buffer count"); Plume sets the value on the chain after it is made.
  const backend::SwapChainFactoryScope factory(device_->device(), factory_wrapper_);
  through_wrapper_ = factory.wrapped();
  //
  const uint32_t latency = SwapChainFrameLatency(kFramesInFlight, factory.wrapped(),
                                                 test_d3d12_latency_one_ && !queue_);
  // Frame generation on a present queue that is the render queue holds two back buffers at once
  // (frame_generation.h "One graphics queue"): one more buffer than usual.
  const uint32_t buffers = SwapChainBuffers(
      kFramesInFlight, queue_ && larecomp::settings::mcla_gpu_frame_generation_early_copy.Get() &&
                           backend::SharesNativeQueue(device_->queue(), queue_));
  const auto create_chain = [&](const plume::RenderSwapChainDesc& desc) {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
    if (xess_proxy_) {
      return CreateSwapChainWithFallback([&] {
        return static_cast<plume::D3D12CommandQueue*>(Queue())->createSwapChain(
            desc, {xess_proxy_.get(), XessProxy::Create});
      }, [&] {
        const auto reason = g_xess_fg_status.Read().reason;
        if (reason == XessFgReason::kProbing || reason == XessFgReason::kReady) {
          g_xess_fg_status.Set(XessFgReason::kFailed);
        }
        if (!XessProxy::Release(xess_proxy_) || device_->IsLost()) return false;
        REXLOG_WARN("[gpu] XeSS FG: proxy refused; trying an ordinary swap chain");
        return true;
      }, [&] { return Queue()->createSwapChain(desc); });
    }
#endif
#if defined(LARECOMP_GPU_HAS_D3D12)
    if (ActiveBackend() == Backend::kD3D12 && !factory_wrapper_ &&
        larecomp::settings::mcla_gpu_d3d12_chain_hook.Get()) {
      auto chain = static_cast<plume::D3D12CommandQueue*>(Queue())->createSwapChain(
          desc, {nullptr, CreateTestSwapChain});
      if (chain) {
        REXLOG_INFO("[gpu] created the D3D12 swap chain through the debug creation hook");
      }
      return chain;
    }
#endif
    return Queue()->createSwapChain(desc);
  };
  if (UsesHdr10(output)) {
    // The output has to take the HDR10 colour space (D3D12 CheckColorSpaceSupport, Vulkan's
    // surface formats); Plume says no by returning null, with the reason on stderr. The SDR chain
    // is the answer then, made after this one is gone (a window has one flip-model chain).
    // CHECK: with the renderer on one GPU and the display on another, whether D3D12 accepts the HDR10
    // colour space is not verified; a refusal lands in the SDR chain below with the log line.
    const plume::RenderSwapChainDesc hdr_desc(
        window_, FormatFor(true), buffers, present_wait_, latency,
        plume::RenderSwapChainColorSpace::HDR10_ST2084);
    swap_chain_ = create_chain(hdr_desc);
    if (!swap_chain_) {
      REXLOG_WARN("[gpu] hdr: {} would not make an HDR10 swap chain for this window (the output "
                  "does not present the HDR10 colour space, or the surface does not list it; "
                  "Plume's message is on stderr); the SDR swap chain is used",
                  device_->backend_info());
    }
  }
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_VULKAN)
  if (output == PresentOutput::kSdrRgb10 && ActiveBackend() == Backend::kVulkan) {
    const plume::RenderSwapChainDesc rgb10_desc(window_, FormatFor(true), buffers,
                                               present_wait_, latency,
                                               plume::RenderSwapChainColorSpace::SRGB_NONLINEAR);
    swap_chain_ = Queue()->createSwapChain(rgb10_desc);
    // Plume may pick another colour space or return an empty wrapper for an unsupported format.
    // CHECK: confirm the exact pair on the SDR desktop, and the BGRA8 fallback on refusal.
    if (swap_chain_) {
      const auto& vk = static_cast<const plume::VulkanSwapChain&>(*swap_chain_);
      if (vk.pickedSurfaceFormat.format != VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
          vk.pickedSurfaceFormat.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        swap_chain_.reset();
      }
    }
    if (!swap_chain_) {
      REXLOG_WARN("[gpu] SDR via RGB10A2: the Vulkan surface did not accept RGB10A2 with sRGB; using SDR");
    }
  }
#endif
  if (swap_chain_) {
    format_ = FormatFor(true);
    output_ = output;
  }
  if (!swap_chain_) {
    const plume::RenderSwapChainDesc desc(window_, kSdrFormat, buffers, present_wait_,
                                          latency);
    swap_chain_ = create_chain(desc);
  }
  if (!swap_chain_) {
    REXLOG_ERROR("[gpu] Plume could not create the swap chain");
    return false;
  }
  if (ChainIsUnusable(*swap_chain_)) {
    // The window system gave no Vulkan surface, or the surface cannot be presented to (Plume's message,
    // with SDL's, is on stderr). Going on would hand the chain to the driver at the first resize: end
    // here, as any other swap chain failure does.
    const std::string window_system = WindowSystemName();
    REXLOG_ERROR("[gpu] no usable Vulkan surface for this window ({}); the swap chain cannot be made. "
                 "Plume's message is on stderr", window_system);
    device_->Refuse(std::format(": this window cannot show Vulkan pictures ({})", window_system));
    swap_chain_.reset();
    return false;
  }
  if (InitializeBackBuffers(latency)) {
    return true;
  }
  if (sdr_transport()) {
    // CHECK: verify BGRA8 fallback when Vulkan accepts the pair but cannot create buffers.
    REXLOG_WARN("[gpu] {}: could not initialize the Vulkan back buffers. Using SDR",
                PresentOutputName(output_));
    return MakeChain(PresentOutput::kSdr);
  }
  return false;
}

bool SwapChain::InitializeBackBuffers(uint32_t latency) {
  swap_chain_->setVsyncEnabled(vsync_);
  if (SwapChainNeedsInitialResize()) {
    swap_chain_->resize();
  }
  if (swap_chain_->isEmpty()) {
    // A window with no client area yet still gets a chain; the first present
    // rebuilds it. Anything else empty here is a failure.
    if (swap_chain_->getWidth() != 0 && swap_chain_->getHeight() != 0) {
      REXLOG_ERROR("[gpu] the swap chain came back empty");
      ReleaseNativeChain();
      return false;
    }
    REXLOG_WARN("[gpu] window has no area yet; the swap chain is built at the first present");
    return true;
  }
  if (!BuildPerImageObjects()) {
    ReleaseNativeChain();
    return false;
  }
  if (using_xess_proxy()) REXLOG_INFO("[gpu] XeSS FG: pass-through proxy installed");
  REXLOG_INFO("[gpu] swap chain {}x{}, {} buffers, latency {}, vsync {}, present wait {}, {}, "
              "copy source {}",
              width(), height(), image_count(), latency, vsync_ ? "on" : "off",
              present_wait_ ? "on" : "off", PresentOutputName(output_),
              transfer_source() ? "yes" : "no");
  return true;
}

//
//
//
//
//
//
SwapChain::Recreated SwapChain::Recreate(PresentOutput output, bool vsync) {
  if (SharesHdr10SwapChain(output_, output) && vsync == vsync_ &&
      !empty() && !recovery_requested()) {
    output_ = output;
    return Recreated::kChanged;
  }
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  if (xess_proxy_) {
    const auto xell = xess_proxy_->xell;
    return RecreateOn(nullptr, output, vsync, [&] {
      if (!device_->IsLost()) xess_proxy_ = XessProxy::Prepare(*device_, xell);
    });
  }
#endif
  return RecreateOn(queue_, output, vsync);
}

bool SwapChain::InstallXessProxy(bool vsync) {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    if (device_->CheckLost("before XeSS proxy preparation")) return false;
    auto xell = latency::XellForProxy(*device_, *this);
    if (device_->CheckLost("after preparing XeLL for the proxy")) return false;
    auto next = XessProxy::Prepare(*device_, std::move(xell));
    if (!next) return false;
    RecreateOn(nullptr, output_, vsync, [&] { xess_proxy_ = std::move(next); });
    return true;
  }
#else
  (void)vsync;
#endif
  REXLOG_WARN("[gpu] XeSS FG: the pass-through proxy requires Direct3D 12 and the XeSS runtime");
  return false;
}

void SwapChain::RecreateXessProxy(
    const std::function<std::shared_ptr<latency::XellReducer>()>& replace_xell) {
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  RecreateOn(nullptr, output_, vsync_, [&] {
    if (device_->CheckLost("before replacing XeLL for the proxy")) return;
    auto next = replace_xell();
    if (next && !device_->CheckLost("after replacing XeLL for the proxy")) {
      xess_proxy_ = XessProxy::Prepare(*device_, std::move(next));
    }
  });
#else
  (void)replace_xell;
#endif
}

SwapChain::Recreated SwapChain::RecreateOn(plume::RenderCommandQueue* queue, PresentOutput output,
                                           bool vsync, const std::function<void()>& between) {
  if (!device_) {
    return Recreated::kLost;
  }
  const auto previous = output_;
  queue_ = queue;
  vsync_ = vsync;
  const bool released = ReleaseNativeChain();
  if (released && between) {
    between();  // the old chain is gone, the new one not made yet
  }
  // The format asked for, else the one it had: a refused HDR10 chain falls back to SDR inside
  // MakeChain (which says why), and an SDR chain that could not be made is tried in HDR10 again.
  if (!MakeChain(output) && !MakeChain(previous)) {
    output_ = PresentOutput::kSdr;
    return Recreated::kLost;
  }
  return output_ == output ? Recreated::kChanged : Recreated::kKept;
}

bool SwapChain::ReleaseNativeChain() {
  // Framebuffers name the back buffers, so they go before the chain.
  framebuffers_.clear();
  render_semaphores_.clear();
  swap_chain_.reset();
#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
  return XessProxy::Release(xess_proxy_);
#else
  return true;
#endif
}

void SwapChain::Shutdown() {
  ReleaseNativeChain();
  g_xess_fg_status.ClearEffective();
#if defined(_WIN32)
  display_probe_.reset();
#endif
  present_topology_ = PresentTopology::kUnknown;
  device_ = nullptr;
  queue_ = nullptr;
}

bool SwapChain::NeedsRebuild() const {
  return swap_chain_ && (empty() || backend::NeedsSwapChainResize(*swap_chain_, recovery_requested()));
}

bool SwapChain::Rebuild() {
  if (!swap_chain_) {
    return false;
  }
  if (using_xess_proxy() && recovery_requested()) {
    return RecreateOn(nullptr, output_, vsync_) != Recreated::kLost;
  }
  // The pacer is paused: any pending failure referred to the buffers being replaced.
  recovery_requested_.store(false, std::memory_order_release);
  // Plume's D3D12 resize() releases the back buffers, so nothing may still
  // reference them.
  framebuffers_.clear();
  render_semaphores_.clear();
  if (CanResizeInPlace(*swap_chain_)) {
    const bool resized = swap_chain_->resize();
    if (resized && BuildPerImageObjects()) {
      ++display_revision_;
      REXLOG_INFO("[gpu] swap chain rebuilt at {}x{}", width(), height());
      return true;
    }
    if (!resized && width() && height()) {
      // A zero-area window keeps its native chain for restore.
      REXLOG_ERROR("[gpu] swap chain resize to {}x{} failed", swap_chain_->getWidth(),
                   swap_chain_->getHeight());
    }
  }
  if (!CanResizeInPlace(*swap_chain_) ||
      ((using_xess_proxy() || sdr_transport()) && width() && height())) {
    // A failed ResizeBuffers or GetBuffer can leave DXGI's wrappers with no resources.
    // The SDR transport also uses lost-chain recovery so a failed resize can fall back to SDR.
    REXLOG_ERROR("[gpu] swap chain cannot resize in place; recreating");
    ReleaseNativeChain();
  }
  return false;
}

bool SwapChain::empty() const {
  return !swap_chain_ || swap_chain_->isEmpty() || framebuffers_.empty();
}

AcquireResult SwapChain::Acquire(plume::RenderCommandSemaphore* signal, uint32_t* image,
                                PresentPath path) {
  if (!image || empty()) {
    return AcquireResult::kFailed;
  }
  const ScopedGpuWait wait;  // may block for a free image
  // Vulkan: the acquire needs the chain to itself, so the latency reducer's calls on the update
  // thread that name it wait (latency.h).
  const latency::SwapChainUse use;
  const std::lock_guard lock(use_mutex_);
  const ScopedGpuWaitDetail detail(GpuWaitKind::kAcquire);
  const AcquireResult result = path == PresentPath::kVulkanTryAcquire
      ? backend::TryAcquireVulkanImage(swap_chain_.get(), signal, image)
      : (swap_chain_->acquireTexture(signal, image) ? AcquireResult::kAcquired
                                                   : AcquireResult::kFailed);
  if (result == AcquireResult::kFailed) {
    recovery_requested_.store(true, std::memory_order_release);
  }
  return result;
}

PresentResult SwapChain::Present(uint32_t image, PresentPath path, int64_t* present_at
#if defined(LARECOMP_GPU_HAS_METAL)
                                 , const metal_frame_log::Token& metal_log, bool generated,
                                 const metal_frame_log::CopyToken& metal_copy
#endif
                                 ) {
  if (!swap_chain_ || image >= render_semaphores_.size()) {
    return PresentResult::kFailed;
  }
  const ScopedGpuWait wait;  // may block on the queue of presents
  // Vulkan: the present needs the chain to itself, so the latency reducer's calls on the update
  // thread that name it wait (latency.h).
  const latency::SwapChainUse use;
  const std::lock_guard lock(use_mutex_);
  if (present_at) {
    *present_at = performance::NowNs();
  }
#if defined(LARECOMP_GPU_HAS_METAL)
  const auto metal_present = metal_frame_log::PreparePresent(
      metal_log, swap_chain_->getTexture(image), generated, metal_copy, width(), height());
#endif
  PresentResult result;
  if (path == PresentPath::kDxgiNowait) {
    result = backend::PresentD3D12Nowait(swap_chain_.get());
#if defined(LARECOMP_GPU_HAS_D3D12)
  } else if (path == PresentPath::kD3D12Xell) {
    const auto& chain = static_cast<const plume::D3D12SwapChain&>(*swap_chain_);
    const UINT flags = !vsync_ && (chain.swapChainFlags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)
                           ? DXGI_PRESENT_ALLOW_TEARING : 0;
    const ScopedGpuWaitDetail detail(GpuWaitKind::kPresentCall);
    result = SUCCEEDED(chain.d3d->Present(XellPresentInterval(vsync_), flags))
                 ? PresentResult::kPresented : PresentResult::kFailed;
#endif
  } else {
    plume::RenderCommandSemaphore* waits[] = {render_semaphores_[image].get()};
    // Plume's call includes its own Vulkan queue lock. The other waits are measured separately.
    const ScopedGpuWaitDetail detail(GpuWaitKind::kPresentCall);
    result = swap_chain_->present(image, waits, 1) ? PresentResult::kPresented : PresentResult::kFailed;
  }
  if (result == PresentResult::kFailed) {
    recovery_requested_.store(true, std::memory_order_release);
  }
#if defined(LARECOMP_GPU_HAS_METAL)
  metal_frame_log::CompletePresent(metal_present, result == PresentResult::kPresented);
#endif
  return result;
}

void SwapChain::SetVsync(bool vsync) {
  if (swap_chain_ && vsync_ != vsync) {
    swap_chain_->setVsyncEnabled(vsync);
    vsync_ = vsync;
  }
}

bool SwapChain::SetHdrMetadata(const plume::RenderHdrMetadata& metadata) {
  if (!UsesHdr10(output_) || !swap_chain_) {
    return false;
  }
  // Vulkan: vkSetHdrMetadataEXT needs the chain to itself too (as Present and Acquire).
  const latency::SwapChainUse use;
  const std::lock_guard lock(use_mutex_);
  return swap_chain_->setHdrMetadata(metadata);
}

void SwapChain::WaitForPresentSlot() {
  if (present_wait_ && swap_chain_ && !swap_chain_->isEmpty()) {
    const ScopedGpuWait wait;
    const ScopedGpuWaitDetail detail(GpuWaitKind::kPresentSlot);
    swap_chain_->wait();
  }
}

bool SwapChain::QueryPresentStatistics(backend::PresentStatistics& out) const {
  return swap_chain_ && backend::QueryPresentStatistics(swap_chain_.get(), out);
}

plume::RenderTexture* SwapChain::texture(uint32_t image) const {
  return swap_chain_->getTexture(image);
}

uint32_t SwapChain::width() const {
  return swap_chain_ ? swap_chain_->getWidth() : 0;
}

uint32_t SwapChain::height() const {
  return swap_chain_ ? swap_chain_->getHeight() : 0;
}

bool SwapChain::transfer_source() const {
  if (!swap_chain_) return false;
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == Backend::kVulkan) {
    const auto& vk = static_cast<const plume::VulkanSwapChain&>(*swap_chain_);
    return (vk.createInfo.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
  }
#endif
  return true;
}

bool SwapChain::BuildPerImageObjects() {
  auto* device = device_ ? device_->device() : nullptr;
  if (!device || !swap_chain_ || swap_chain_->isEmpty()) {
    return false;
  }
  const uint32_t count = swap_chain_->getTextureCount();
  if (!count) {
    REXLOG_ERROR("[gpu] the swap chain reported no back buffers");
    return false;
  }
  // The caller has already released the previous set. Publish the next set only
  // after every back buffer and both of its dependent objects are usable.
  //
  decltype(render_semaphores_) render_semaphores;
  decltype(framebuffers_) framebuffers;
  framebuffers.reserve(count);
  render_semaphores.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    plume::RenderTexture* back = swap_chain_->getTexture(i);
    if (!HasBackBuffer(back)) {
      REXLOG_ERROR("[gpu] swap chain back buffer {} is unavailable", i);
      return false;
    }
#if defined(LARECOMP_GPU_HAS_METAL)
    if (ActiveBackend() != Backend::kMetal)
#endif
      back->setName(std::format("swap chain image {}", i));
    const plume::RenderTexture* colors[] = {back};
    auto fb = device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1));
    if (backend::IsNullBacked(fb.get())) {
      REXLOG_ERROR("[gpu] could not create the framebuffer of back buffer {}", i);
      return false;
    }
    auto sem = device->createCommandSemaphore();
    if (!HasRenderSemaphore(sem.get())) {
      REXLOG_ERROR("[gpu] could not create the semaphore of back buffer {}", i);
      return false;
    }
    framebuffers.push_back(std::move(fb));
    render_semaphores.push_back(std::move(sem));
  }
  framebuffers_ = std::move(framebuffers);
  render_semaphores_ = std::move(render_semaphores);
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == Backend::kVulkan) {
    const auto& vk = static_cast<const plume::VulkanSwapChain&>(*swap_chain_);
    REXLOG_INFO("[gpu] Vulkan swap chain: format={} color_space={} present_mode={} "
                "min_images={} images={} composite_alpha={:#x} nv_latency_create={}",
                static_cast<int>(vk.createInfo.imageFormat),
                static_cast<int>(vk.createInfo.imageColorSpace),
                static_cast<int>(vk.createdPresentMode), vk.createInfo.minImageCount, count,
                static_cast<unsigned>(vk.createInfo.compositeAlpha), vk.latencyMode);
  }
#endif
  return true;
}

}  // namespace mcla::gpu

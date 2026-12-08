#pragma once

#ifdef LARECOMP_XESS_ENABLED

#include <xell/xell_d3d12.h>
#include <xess/xess_d3d12.h>
#include <xess/xess_vk.h>
#include <xess_fg/xefg_swapchain_d3d12.h>
#include <xess_fg/xefg_swapchain_debug.h>

// Use the same lists to declare and resolve the typed function tables.
#define LARECOMP_XESS_SR_EXPORTS(X) \
  X(xessGetIntelXeFXVersion) \
  X(xessGetProperties) \
  X(xessGetOptimalInputResolution) \
  X(xessGetPipelineBuildStatus) \
  X(xessSetExposureMultiplier) \
  X(xessSetMaxResponsiveMaskValue) \
  X(xessSetLoggingCallback) \
  X(xessIsOptimalDriver) \
  X(xessDestroyContext) \
  X(xessD3D12CreateContext) \
  X(xessD3D12BuildPipelines) \
  X(xessD3D12Init) \
  X(xessD3D12Execute) \
  X(xessVKGetRequiredInstanceExtensions) \
  X(xessVKGetRequiredDeviceExtensions) \
  X(xessVKGetRequiredDeviceFeatures) \
  X(xessVKCreateContext) \
  X(xessVKBuildPipelines) \
  X(xessVKInit) \
  X(xessVKExecute)

#define LARECOMP_XESS_LL_EXPORTS(X) \
  X(xellD3D12CreateContext) \
  X(xellDestroyContext) \
  X(xellSetSleepMode) \
  X(xellGetSleepMode) \
  X(xellSleep) \
  X(xellAddMarkerData) \
  X(xellSetLoggingCallback) \
  X(xellGetFramesReports)

#define LARECOMP_XESS_FG_EXPORTS(X) \
  X(xefgSwapChainGetProperties) \
  X(xefgSwapChainDestroy) \
  X(xefgSwapChainSetLoggingCallback) \
  X(xefgSwapChainSetLatencyReduction) \
  X(xefgSwapChainGetPipelineBuildStatus) \
  X(xefgSwapChainD3D12CreateContext) \
  X(xefgSwapChainD3D12GetProperties) \
  X(xefgSwapChainD3D12BuildPipelines) \
  X(xefgSwapChainD3D12GetInitializationParameters) \
  X(xefgSwapChainD3D12InitFromSwapChainDesc) \
  X(xefgSwapChainD3D12InitFromSwapChain) \
  X(xefgSwapChainD3D12GetSwapChainPtr) \
  X(xefgSwapChainD3D12TagFrameResource) \
  X(xefgSwapChainTagFrameConstants) \
  X(xefgSwapChainSetUiCompositionState) \
  X(xefgSwapChainSetPresentId) \
  X(xefgSwapChainGetLastPresentStatus) \
  X(xefgSwapChainSetEnabled) \
  X(xefgSwapChainSetNumInterpolatedFrames) \
  X(xefgSwapChainEnableDebugFeature)

namespace mcla::gpu::xess {

#define LARECOMP_XESS_DECLARE(name) decltype(&::name) name{};
struct SrApi {
  LARECOMP_XESS_DECLARE(xessGetVersion)
  LARECOMP_XESS_SR_EXPORTS(LARECOMP_XESS_DECLARE)
};
struct LlApi {
  LARECOMP_XESS_DECLARE(xellGetVersion)
  LARECOMP_XESS_LL_EXPORTS(LARECOMP_XESS_DECLARE)
};
struct FgApi {
  LARECOMP_XESS_DECLARE(xefgSwapChainGetVersion)
  LARECOMP_XESS_FG_EXPORTS(LARECOMP_XESS_DECLARE)
};
#undef LARECOMP_XESS_DECLARE

// Tables are available for the lifetime of the process after validation.
const SrApi* GetSrApi();
const LlApi* GetLlApi();
const FgApi* GetFgApi();

}  // namespace mcla::gpu::xess

#endif

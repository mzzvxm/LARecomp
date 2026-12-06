// DLSS Super Resolution and DLAA on Linux through NVIDIA NGX directly (no Streamline, which is
// Windows only): the same DlssBackend (temporal_dlss.h) the temporal system drives, built with
// the pinned NVIDIA DLSS SDK and with its runtime library next to the executable.
//
// Simple by design: NGX starts on the render thread at Probe (the device already has NGX's
// extensions, plume_vulkan.cpp), the feature is made in the frame's own command buffer at the
// first dispatch of a request (a short pause at a switch), and the frame ring releases old features
// once the GPU is done with them. Frame generation, Reflex and Ray Reconstruction are
// not offered (Streamline-only here).

#include "temporal_dlss.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <utility>

#include <unistd.h>

#include <rex/logging/log_category.h>
#include <rex/string/text.h>

#include "backend.h"
#include "device.h"
#include "frame.h"
#include "settings/larecomp_settings.h"
#include "spdlog_console.h"  // LarecompLogFolder()

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs.h>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_vk.h>
#include <nvsdk_ngx_params.h>
#include <nvsdk_ngx_vk.h>

namespace mcla::gpu {

namespace {

constexpr const char* kPrefix = "[gpu] dlss (ngx):";
constexpr uint32_t kMaxNgxLogLines = 200;
// The project's own id (temporal_dlss.cpp's): DLSS needs no NVIDIA application id for a custom engine.
constexpr const char* kProjectId = "ee04879d-28bc-46b8-a12d-8a0bdff650dc";
constexpr const char* kEngineVersion = "1.0.0";
using Clock = std::chrono::steady_clock;

std::filesystem::path ExeDirectory() {
  std::error_code ec;
  std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? std::filesystem::current_path(ec) : exe.parent_path();
}

std::string ResultText(NVSDK_NGX_Result r) {
  switch (r) {
    case NVSDK_NGX_Result_Success: return "success";
    case NVSDK_NGX_Result_FAIL_FeatureNotSupported: return "feature not supported (0xBAD00001)";
    case NVSDK_NGX_Result_FAIL_PlatformError: return "platform error (0xBAD00002)";
    case NVSDK_NGX_Result_FAIL_FeatureAlreadyExists: return "feature already exists";
    case NVSDK_NGX_Result_FAIL_FeatureNotFound: return "feature not found (no DLSS library?)";
    case NVSDK_NGX_Result_FAIL_InvalidParameter: return "invalid parameter";
    case NVSDK_NGX_Result_FAIL_NotInitialized: return "NGX not initialized";
    case NVSDK_NGX_Result_FAIL_UnsupportedInputFormat: return "unsupported input format";
    case NVSDK_NGX_Result_FAIL_OutOfGPUMemory: return "out of video memory";
    case NVSDK_NGX_Result_FAIL_OutOfDate: return "driver out of date";
    default: return std::format("{:#x}", uint32_t(r));
  }
}

NVSDK_NGX_PerfQuality_Value NgxMode(UpscaleMode mode) {
  switch (mode) {
    case UpscaleMode::kQuality: return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    case UpscaleMode::kBalanced: return NVSDK_NGX_PerfQuality_Value_Balanced;
    case UpscaleMode::kPerformance: return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    case UpscaleMode::kUltraPerformance: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
    default: return NVSDK_NGX_PerfQuality_Value_DLAA;
  }
}

// The archive uses libstdc++, while the game can use libc++. Pass only C ABI
// values and keep a vendor exception from escaping into the renderer.
template <typename Function, typename... Args>
NVSDK_NGX_Result CallNgx(Function call, Args&&... args) noexcept {
  try {
    return call(std::forward<Args>(args)...);
  } catch (...) {
    return NVSDK_NGX_Result_FAIL_PlatformError;
  }
}

void NVSDK_CONV NgxLog(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) noexcept {
  if (!message) {
    return;
  }
  static std::atomic<uint32_t> lines{0};
  const uint32_t count = lines.fetch_add(1, std::memory_order_relaxed);
  if (count > kMaxNgxLogLines) {
    return;
  }
  try {
    if (count == kMaxNgxLogLines) {
      REXLOG_WARN("{} further NGX log messages suppressed after {} lines", kPrefix, kMaxNgxLogLines);
      return;
    }
    std::string text(message);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
      text.pop_back();
    }
    REXLOG_INFO("{} ngx: {}", kPrefix, text);
  } catch (...) {
    // Logging must not unwind into NGX.
  }
}

NVSDK_NGX_Resource_VK Resource(const TemporalImage& image, const backend::NativeImage& native,
                               bool write) {
  return NVSDK_NGX_Create_ImageView_Resource_VK(
      VkImageView(native.view), VkImage(native.resource), {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
      VkFormat(native.native_format), image.width, image.height, write);
}

}  // namespace

struct DlssBackend::Impl {
  Device* device = nullptr;
  FrameRing* frames = nullptr;
  VkDevice vk_device = VK_NULL_HANDLE;

  mutable std::mutex mu;  // `status` (read by the menu's thread)
  BackendStatus status;

  // ---- render thread only
  bool ngx_up = false;
  bool shut_down = false;
  NVSDK_NGX_Parameter* params = nullptr;
  NVSDK_NGX_Handle* feature = nullptr;
  BackendRequest request;   // the current context's request (Request / Commit)
  bool has_request = false;
  // What `feature` was made for.
  UpscaleMode feature_mode = UpscaleMode::kNativeAa;
  uint32_t feature_in[2] = {};
  uint32_t feature_out[2] = {};
  bool feature_dispatched = false;
  uint64_t dispatches = 0;
  uint64_t features_made = 0;

  bool Usable() const {
    std::lock_guard lock(mu);
    return status.dlss && !status.failed;
  }

  void Settle(BackendState state, bool dlss, const std::string& reason) {
    {
      std::lock_guard lock(mu);
      status.state = state;
      status.dlss = dlss;
      status.reason = reason;
      if (dlss) {
        status.provider = "NVIDIA DLSS (NGX)";
      }
    }
    PublishDlssAvailability(true, dlss, false, false);
  }

  void RetireFeature() {
    if (feature) {
      frames->RetireAction([old = feature] { CallNgx(NVSDK_NGX_VULKAN_ReleaseFeature, old); });
      feature = nullptr;
    }
    feature_dispatched = false;
  }

  bool Init(std::string* why);
  bool MakeFeature(VkCommandBuffer cmd, const TemporalInputs& in, std::string* why);
};

DlssBackend::DlssBackend() : impl_(std::make_unique<Impl>()) {}

DlssBackend::~DlssBackend() {
  Shutdown();
}

bool DlssBackend::Impl::Init(std::string* why) {
  const backend::NativeDevice native = backend::NativeDeviceOf(device->device());
  if (!native.device || !native.physical_device || !native.instance ||
      !native.get_device_proc_addr || !native.get_instance_proc_addr) {
    *why = "the Vulkan device's handles are not known";
    return false;
  }
  vk_device = VkDevice(native.device);
  const std::filesystem::path exe_dir = ExeDirectory();
  std::error_code ec;
  const std::filesystem::path data_dir = LarecompLogFolder() / "ngx";
  std::filesystem::create_directories(data_dir, ec);
  const std::wstring exe_dir_w = rex::string::ToWideString(exe_dir.string());
  const std::wstring data_dir_w = rex::string::ToWideString((ec ? exe_dir : data_dir).string());
  const wchar_t* paths[] = {exe_dir_w.c_str()};

  NVSDK_NGX_FeatureCommonInfo info{};
  info.PathListInfo.Path = paths;
  info.PathListInfo.Length = 1;
  info.LoggingInfo.LoggingCallback = NgxLog;
  info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
  info.LoggingInfo.DisableOtherLoggingSinks = true;

  NVSDK_NGX_Result r = CallNgx(
      NVSDK_NGX_VULKAN_Init_with_ProjectID, kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, kEngineVersion, data_dir_w.c_str(),
      VkInstance(native.instance), VkPhysicalDevice(native.physical_device), vk_device,
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(native.get_instance_proc_addr),
      reinterpret_cast<PFN_vkGetDeviceProcAddr>(native.get_device_proc_addr), &info,
      NVSDK_NGX_Version_API);
  if (NVSDK_NGX_FAILED(r)) {
    *why = "NGX did not start: " + ResultText(r);
    return false;
  }
  ngx_up = true;

  NVSDK_NGX_Parameter* caps = nullptr;
  r = CallNgx(NVSDK_NGX_VULKAN_GetCapabilityParameters, &caps);
  if (NVSDK_NGX_FAILED(r) || !caps) {
    *why = "NGX gave no capabilities: " + ResultText(r);
    return false;
  }
  int available = 0;
  int needs_driver = 0;
  unsigned major = 0;
  unsigned minor = 0;
  CallNgx(NVSDK_NGX_Parameter_GetI, caps, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver);
  CallNgx(NVSDK_NGX_Parameter_GetUI, caps, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &major);
  CallNgx(NVSDK_NGX_Parameter_GetUI, caps, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &minor);
  CallNgx(NVSDK_NGX_Parameter_GetI, caps, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
  if (!available) {
    int init = 0;
    CallNgx(NVSDK_NGX_Parameter_GetI, caps, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &init);
    CallNgx(NVSDK_NGX_VULKAN_DestroyParameters, caps);
    *why = needs_driver ? std::format("the driver is too old (DLSS needs {}.{} or newer)", major, minor)
                        : "DLSS is not available on this GPU: " + ResultText(NVSDK_NGX_Result(init)) +
                              " (is libnvidia-ngx-dlss.so.* next to the game?)";
    return false;
  }
  CallNgx(NVSDK_NGX_VULKAN_DestroyParameters, caps);
  r = CallNgx(NVSDK_NGX_VULKAN_AllocateParameters, &params);
  if (NVSDK_NGX_FAILED(r) || !params) {
    *why = "NGX could not allocate parameters: " + ResultText(r);
    return false;
  }
  return true;
}

void DlssBackend::Probe(Device& device, FrameRing& frames) {
  Impl& i = *impl_;
  i.device = &device;
  i.frames = &frames;
  {
    std::lock_guard lock(i.mu);
    i.status.state = BackendState::kProbing;
  }
  if (ActiveBackend() != Backend::kVulkan) {
    i.Settle(BackendState::kUnavailable, false, "DLSS through NGX needs the Vulkan backend");
    return;
  }
  const auto& desc = device.description();
  if (desc.vendor != plume::RenderDeviceVendor::NVIDIA) {
    REXLOG_INFO("{} not offered: '{}' is not an NVIDIA graphics card", kPrefix, desc.name);
    i.Settle(BackendState::kUnavailable, false, "this is not an NVIDIA graphics card");
    return;
  }
  if (!device.device() || device.IsLost()) {
    i.Settle(BackendState::kUnavailable, false, "there is no graphics device");
    return;
  }
  const auto began = Clock::now();
  std::string why;
  if (!i.Init(&why)) {
    REXLOG_WARN("{} DLSS is not offered: {}", kPrefix, why);
    i.Settle(BackendState::kUnavailable, false, why);
    return;
  }
  const double ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
  REXLOG_INFO("{} NGX started on '{}' in {:.0f} ms: DLSS and DLAA can run", kPrefix, desc.name, ms);
  i.Settle(BackendState::kAvailable, true, {});
}

BackendStatus DlssBackend::Status() const {
  std::lock_guard lock(impl_->mu);
  return impl_->status;
}

void DlssBackend::Request(const BackendRequest& request) {
  Impl& i = *impl_;
  i.request = request;
  i.has_request = true;
}

bool DlssBackend::Ready(const BackendRequest&) const {
  return impl_->ngx_up && impl_->Usable();
}

bool DlssBackend::Busy() const {
  return false;
}

void DlssBackend::AskModes(const ModeSizes&) {}

ModeVerdicts DlssBackend::Modes(const ModeSizes&) const {
  ModeVerdicts all;
  for (ModeVerdict& v : all.verdict) {
    v = impl_->Usable() ? ModeVerdict::kRuns : ModeVerdict::kRefused;
  }
  return all;
}

void DlssBackend::Prepare(const BackendRequest&) {}

bool DlssBackend::PreparedReady(const BackendRequest& request) const {
  return Ready(request);
}

bool DlssBackend::Commit(const BackendRequest& request) {
  if (!Ready(request)) {
    return false;
  }
  Request(request);
  return true;
}

void DlssBackend::CancelPrepared() {}

void DlssBackend::Release() {
  Impl& i = *impl_;
  i.RetireFeature();
  i.has_request = false;
}

void DlssBackend::Fail(const std::string& reason) {
  Impl& i = *impl_;
  bool first = false;
  {
    std::lock_guard lock(i.mu);
    first = !i.status.failed;
    i.status.failed = true;
    i.status.reason = reason;
  }
  if (first) {
    REXLOG_WARN("{} DLSS is off for this session: {}", kPrefix, reason);
  }
  i.RetireFeature();
  PublishDlssAvailability(true, false, false, false);
}

bool DlssBackend::PrewarmPending() const {
  return false;
}

bool DlssBackend::PrewarmNext(UpscaleMode*) {
  return false;
}

void DlssBackend::Prewarm(const BackendRequest&) {}

bool DlssBackend::Impl::MakeFeature(VkCommandBuffer cmd, const TemporalInputs& in, std::string* why) {
  RetireFeature();
  const UpscaleMode mode = has_request ? request.mode : UpscaleMode::kNativeAa;
  // The size the feature takes as its input: the request's scene size, or the frame's if larger.
  uint32_t in_size[2];
  for (int axis = 0; axis < 2; ++axis) {
    in_size[axis] = std::max(in.render_size[axis], has_request ? request.render_size[axis] : 0u);
  }
  // Leave the render preset hints unset so NVIDIA selects the defaults for each mode.
  NVSDK_NGX_DLSS_Create_Params cp{};
  cp.Feature.InWidth = in_size[0];
  cp.Feature.InHeight = in_size[1];
  cp.Feature.InTargetWidth = in.output_size[0];
  cp.Feature.InTargetHeight = in.output_size[1];
  cp.Feature.InPerfQualityValue = NgxMode(mode);
  // The scene colour is linear HDR with no exposure of its own; depth is 1 near, 0 far; the vectors
  // are at the render size without the jitter (temporal_dlss.cpp OptionsFor, FillStaticConstants).
  cp.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure |
                            NVSDK_NGX_DLSS_Feature_Flags_DepthInverted | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
  cp.InEnableOutputSubrects = false;
  const auto began = Clock::now();
  const NVSDK_NGX_Result r = CallNgx(NGX_VULKAN_CREATE_DLSS_EXT, cmd, 1u, 1u, &feature, params, &cp);
  const double ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
  if (NVSDK_NGX_FAILED(r) || !feature) {
    feature = nullptr;
    *why = std::format("the DLSS feature could not be made for {}x{} to {}x{}: {}", in_size[0], in_size[1],
                       in.output_size[0], in.output_size[1], ResultText(r));
    return false;
  }
  feature_mode = mode;
  feature_in[0] = in_size[0];
  feature_in[1] = in_size[1];
  feature_out[0] = in.output_size[0];
  feature_out[1] = in.output_size[1];
  feature_dispatched = false;
  ++features_made;
  REXLOG_INFO("{} feature {} made in {:.0f} ms: {} {}x{} to {}x{}", kPrefix, features_made, ms,
              ModeInfoOf(Upscaler::kDlss, mode).name, in_size[0], in_size[1], in.output_size[0],
              in.output_size[1]);
  return true;
}

bool DlssBackend::Upscale(plume::RenderCommandList* list, const TemporalInputs& in) {
  Impl& i = *impl_;
  const auto fail = [this](const std::string& why) {
    Fail(why);
    return false;
  };
  if (!i.ngx_up || !i.Usable()) {
    return fail("DLSS is not running");
  }
  const VkCommandBuffer cmd = VkCommandBuffer(backend::NativeListHandle(list));
  if (!cmd) {
    return fail("the command list has no native object");
  }
  const backend::NativeImage color = backend::NativeImageOf(in.color.texture, backend::ImageUse::kComputeRead);
  const backend::NativeImage depth = backend::NativeImageOf(in.depth.texture, backend::ImageUse::kComputeRead);
  const backend::NativeImage motion = backend::NativeImageOf(in.motion.texture, backend::ImageUse::kComputeRead);
  const backend::NativeImage output = backend::NativeImageOf(in.output.texture, backend::ImageUse::kStorage);
  if (!color.resource || !color.view || !depth.resource || !depth.view || !motion.resource || !motion.view ||
      !output.resource || !output.view) {
    return fail("an input image has no native image or view");
  }
  const UpscaleMode mode = i.has_request ? i.request.mode : UpscaleMode::kNativeAa;
  const bool stale = !i.feature || i.feature_mode != mode || i.feature_out[0] != in.output_size[0] ||
                     i.feature_out[1] != in.output_size[1] || in.render_size[0] > i.feature_in[0] ||
                     in.render_size[1] > i.feature_in[1] ||
                     (i.has_request && (i.request.render_size[0] != i.feature_in[0] ||
                                        i.request.render_size[1] != i.feature_in[1]) &&
                      (i.request.render_size[0] >= in.render_size[0] &&
                       i.request.render_size[1] >= in.render_size[1]));
  if (stale) {
    std::string why;
    if (!i.MakeFeature(cmd, in, &why)) {
      return fail(why);
    }
  }

  NVSDK_NGX_Resource_VK color_res = Resource(in.color, color, false);
  NVSDK_NGX_Resource_VK depth_res = Resource(in.depth, depth, false);
  NVSDK_NGX_Resource_VK motion_res = Resource(in.motion, motion, false);
  NVSDK_NGX_Resource_VK output_res = Resource(in.output, output, true);
  NVSDK_NGX_VK_DLSS_Eval_Params ep{};
  ep.Feature.pInColor = &color_res;
  ep.Feature.pInOutput = &output_res;
  ep.Feature.InSharpness = 0.0f;
  ep.pInDepth = &depth_res;
  ep.pInMotionVectors = &motion_res;
  // Render pixels, +x right and +y down: what this frame's draws were moved by.
  ep.InJitterOffsetX = in.jitter[0];
  ep.InJitterOffsetY = in.jitter[1];
  ep.InRenderSubrectDimensions = {in.render_size[0], in.render_size[1]};
  const bool reset = in.reset || !i.feature_dispatched;
  ep.InReset = reset ? 1 : 0;
  // Previous minus current in render pixels: times the scale they are pixels.
  ep.InMVScaleX = in.motion_scale[0];
  ep.InMVScaleY = in.motion_scale[1];
  ep.InPreExposure = 1.0f;
  ep.InExposureScale = 1.0f;
  // The first mask tag sends the reactive mask as the bias-current-colour input, as in Streamline.
  NVSDK_NGX_Resource_VK mask_res{};
  const uint32_t tag_bits = uint32_t(larecomp::settings::mcla_gpu_dlss_mask_tags.Get());
  if (in.mask.texture && (tag_bits & 1u) != 0) {
    const backend::NativeImage mask = backend::NativeImageOf(in.mask.texture, backend::ImageUse::kComputeRead);
    if (mask.resource && mask.view) {
      mask_res = Resource(in.mask, mask, false);
      ep.pInBiasCurrentColorMask = &mask_res;
    }
  }
  const NVSDK_NGX_Result r = CallNgx(NGX_VULKAN_EVALUATE_DLSS_EXT, cmd, i.feature, i.params, &ep);
  if (NVSDK_NGX_FAILED(r)) {
    return fail("the DLSS evaluation failed: " + ResultText(r));
  }
  i.feature_dispatched = true;
  if (i.dispatches++ == 0) {
    REXLOG_INFO("{} first dispatch recorded: {}x{} to {}x{}, jitter {:+.3f}, {:+.3f}, reset {}", kPrefix,
                in.render_size[0], in.render_size[1], in.output_size[0], in.output_size[1], in.jitter[0],
                in.jitter[1], reset ? "yes" : "no");
  }
  return true;
}

void DlssBackend::RequestCompanion(const BackendRequest&) {}
void DlssBackend::ReleaseCompanion() {}
bool DlssBackend::CompanionReady(const BackendRequest&) const {
  return false;
}
bool DlssBackend::LastUpscaleUsedCompanion() const {
  return false;
}
std::string DlssBackend::CompanionSummary() const {
  return "Ray Reconstruction is not offered by the NGX backend";
}

void DlssBackend::Shutdown() {
  Impl& i = *impl_;
  if (i.shut_down) {
    return;
  }
  i.shut_down = true;
  if (!i.ngx_up) {
    return;
  }
  // The renderer has drained the frame ring, including its NGX release actions.
  if (i.feature) {
    CallNgx(NVSDK_NGX_VULKAN_ReleaseFeature, i.feature);
    i.feature = nullptr;
  }
  if (i.params) {
    CallNgx(NVSDK_NGX_VULKAN_DestroyParameters, i.params);
    i.params = nullptr;
  }
  CallNgx(NVSDK_NGX_VULKAN_Shutdown1, i.vk_device);
  i.ngx_up = false;
  REXLOG_INFO("{} NGX shut down ({} feature(s) made, {} dispatches)", kPrefix, i.features_made, i.dispatches);
}

std::unique_ptr<TemporalBackend> MakeDlssBackend() {
  return std::make_unique<DlssBackend>();
}

// ---- the Streamline-only parts of temporal_dlss.h: none of them on this backend ------------------

namespace dlss {

void BeforeDevice(Backend, const std::string&) {}
void* VulkanInstanceProcAddr() {
  return nullptr;
}
void AbandonVulkanHook(const std::string&) {}
bool SwapChainUpgradePending() {
  return false;
}
bool UpgradeSwapChain(void**) {
  return false;
}
void SwapChainRecreated() {}

RayReconstructionFacts GetRayReconstructionFacts() {
  RayReconstructionFacts facts;
  facts.queried = true;
  facts.why = "the NGX backend (Linux) has no Ray Reconstruction";
  return facts;
}
FrameGenerationFacts GetFrameGenerationFacts() {
  FrameGenerationFacts facts;
  facts.queried = true;
  facts.why = "the NGX backend (Linux) has no frame generation";
  return facts;
}
bool FrameGenerationFilesPresent(std::string* missing) {
  if (missing) {
    *missing = "the NGX backend (Linux) has no frame generation";
  }
  return false;
}
LoadResult LoadFrameGeneration(bool, std::string* why) {
  if (why) {
    *why = "the NGX backend (Linux) has no frame generation";
  }
  return LoadResult::kFailed;
}
bool UpgradeFactory(void**) {
  return false;
}
void NoteSwapChainProxied(bool) {}
bool SetFrameGenerationOptions(const FrameGenerationOptions&, std::string* why, bool*) {
  if (why) {
    *why = "no frame generation";
  }
  return false;
}
bool TagFrameGeneration(void*, const FrameGenerationInputs&, std::string* why, bool*) {
  if (why) {
    *why = "no frame generation";
  }
  return false;
}
bool ReadFrameGenerationState(FrameGenerationState*, bool, std::string* why, bool*) {
  if (why) {
    *why = "no frame generation";
  }
  return false;
}
void ShutdownFrameGeneration() {}

namespace reflex {
bool Available() {
  return false;
}
ReflexModeResult SetMode(bool, bool, std::string* why) {
  if (why) {
    *why = "no Reflex on the NGX backend";
  }
  return ReflexModeResult::kRefused;
}
bool Sleep(uint32_t) {
  return false;
}
void SetMarker(ReflexMarker, uint32_t) {}
}  // namespace reflex

}  // namespace dlss

}  // namespace mcla::gpu

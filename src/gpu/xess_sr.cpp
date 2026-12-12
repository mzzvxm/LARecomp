#include "xess_sr.h"

#include "temporal_backend.h"

#ifdef LARECOMP_XESS_ENABLED
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "device.h"
#include "frame.h"
#include "vram_room.h"
#include "xess_api.h"
#include "xess_loader.h"
#if defined(LARECOMP_GPU_HAS_VULKAN)
#include "xess_sr_vulkan.h"
#endif
#endif

namespace mcla::gpu {

#ifdef LARECOMP_XESS_ENABLED
namespace {

constexpr xess_quality_settings_t kXeSSQuality[] = {
    XESS_QUALITY_SETTING_AA, XESS_QUALITY_SETTING_QUALITY, XESS_QUALITY_SETTING_BALANCED,
    XESS_QUALITY_SETTING_PERFORMANCE, XESS_QUALITY_SETTING_ULTRA_PERFORMANCE,
    XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS, XESS_QUALITY_SETTING_ULTRA_QUALITY,
};
static_assert(std::size(kXeSSQuality) == size_t(UpscaleMode::kCount));
static_assert(kXeSSQuality[size_t(UpscaleMode::kNativeAa)] == XESS_QUALITY_SETTING_AA &&
              kXeSSQuality[size_t(UpscaleMode::kQuality)] == XESS_QUALITY_SETTING_QUALITY &&
              kXeSSQuality[size_t(UpscaleMode::kBalanced)] == XESS_QUALITY_SETTING_BALANCED &&
              kXeSSQuality[size_t(UpscaleMode::kPerformance)] == XESS_QUALITY_SETTING_PERFORMANCE &&
              kXeSSQuality[size_t(UpscaleMode::kUltraPerformance)] == XESS_QUALITY_SETTING_ULTRA_PERFORMANCE &&
              kXeSSQuality[size_t(UpscaleMode::kUltraQualityPlus)] == XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS &&
              kXeSSQuality[size_t(UpscaleMode::kUltraQuality)] == XESS_QUALITY_SETTING_ULTRA_QUALITY);

using LimitsTable = std::array<std::optional<XeSSInputLimits>, std::size(kXeSSQuality)>;
constexpr uint32_t kInitFlags = XESS_INIT_FLAG_INVERTED_DEPTH | XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE;
static_assert(kInitFlags == ((1u << 1) | (1u << 8)));
std::mutex g_limits_mutex;
std::map<std::pair<uint32_t, uint32_t>, LimitsTable> g_limits;

struct SizeQuery {
  Scale scale;
  UpscaleExtent guest;
  UpscaleExtent output() const { return UpscaleSizeAt(scale, guest); }
};

bool HasLimitsTable(UpscaleExtent size) {
  std::lock_guard lock(g_limits_mutex);
  return g_limits.contains({size.width, size.height});
}

template <typename Call>
xess_result_t SdkCall(Device& device, Call call) {
  std::lock_guard lock(xess::SrMutex());
  if (device.CheckLost("XeSS-SR")) return XESS_RESULT_ERROR_DEVICE;
  return call();
}

void QuerySizes(Device& device, const xess::SrApi& api, xess_context_handle_t context,
                const SizeQuery& query) {
  const UpscaleExtent size = query.output();
  if (HasLimitsTable(size)) return;
  const xess_2d_t output{size.width, size.height};
  LimitsTable table;
  for (const auto& entry : upscale_modes::kXeSSModes) {
    const auto index = size_t(entry.mode);
    xess_2d_t optimal{}, minimum{}, maximum{};
    const auto code = SdkCall(device, [&] {
      return api.xessGetOptimalInputResolution(
          context, &output, kXeSSQuality[index], &optimal, &minimum, &maximum);
    });
    if (device.IsLost()) return;
    if (code != XESS_RESULT_SUCCESS) {
      REXLOG_WARN("[gpu] xess-sr: input {}x{} {} query failed ({})",
                  size.width, size.height, entry.info.name, int(code));
      continue;
    }
    table[index] = XeSSInputLimits{
        {optimal.x, optimal.y}, {minimum.x, minimum.y}, {maximum.x, maximum.y}};
    const auto solved = SolveUpscaleSize(query.scale, query.guest, Upscaler::kXeSS,
                                         entry.mode, table[index]);
    REXLOG_INFO("[gpu] xess-sr: output {}x{} {} optimal {}x{} min {}x{} max {}x{} -> {}x{} ({})",
                size.width, size.height, entry.info.name, optimal.x, optimal.y, minimum.x, minimum.y,
                maximum.x, maximum.y, solved.render.width, solved.render.height,
                solved.verdict == UpscaleSizeVerdict::kReady ? "grid" : "refused; plain scene");
  }
  std::lock_guard lock(g_limits_mutex);
  g_limits.emplace(std::pair{size.width, size.height}, std::move(table));
}

xess_vk_image_view_info VulkanImage(const TemporalImage& image, bool output) {
  const auto native = backend::NativeImageOf(image.texture, output ? backend::ImageUse::kStorage
                                                                 : backend::ImageUse::kComputeRead);
  if (!native.resource || !native.view || !image.width || !image.height ||
      native.mip_levels != 1 || native.array_layers != 1) return {};
  // The temporal depth input is an R32_FLOAT colour image, so every view here
  // covers one colour subresource. The frame owns these views through completion.
  return {reinterpret_cast<VkImageView>(native.view), reinterpret_cast<VkImage>(native.resource),
          {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, VkFormat(native.native_format),
          image.width, image.height};
}

class XeSSSrBackend final : public TemporalBackend {
 public:
  ~XeSSSrBackend() override { Shutdown(); }
  const char* Name() const override { return "XeSS-SR"; }
  void Probe(Device& device, FrameRing& frames) override {
    {
      std::lock_guard lock(mutex_);
      status_.state = BackendState::kProbing;
    }
    PublishXeSSProbe(true, false);
    device_ = &device;
    frames_ = &frames;
    native_ = backend::NativeDeviceOf(device.device());
    vulkan_ = ActiveBackend() == Backend::kVulkan;
    worker_ = std::jthread([this](std::stop_token stop) { Run(stop); });
  }
  void ProbeHeadless(Device& device) {
    PublishXeSSProbe(true, false);
    device_ = &device;
    native_ = backend::NativeDeviceOf(device.device());
    vulkan_ = ActiveBackend() == Backend::kVulkan;
    Run({}, true);
  }
  BackendStatus Status() const override {
    std::lock_guard lock(mutex_);
    return status_;
  }
  void Request(const BackendRequest& request) override {
    if (!preparing_) PrepareContext(request);
  }
  void Prepare(const BackendRequest& request) override {
    preparing_ = true;
    PrepareContext(request);
  }
  bool Ready(const BackendRequest& request) const override {
    std::lock_guard lock(mutex_);
    return !status_.failed && ready_ && *ready_ == request;
  }
  bool PreparedReady(const BackendRequest& request) const override { return Ready(request); }
  bool Commit(const BackendRequest& request) override {
    preparing_ = false;
    return Ready(request);
  }
  void CancelPrepared() override { preparing_ = false; }
  void Release() override {
    preparing_ = false;
    RetireContext();
  }
  bool NoRoom(const BackendRequest& request) const override {
    std::lock_guard lock(mutex_);
    return no_room_ && *no_room_ == request;
  }

  void Fail(const std::string& reason) override {
    if (device_->IsLost()) return;
    REXLOG_WARN("[gpu] xess-sr: {}", reason);
    std::lock_guard lock(mutex_);
    status_.failed = true;
    status_.reason = reason;
    PublishXeSSProbe(true, true, false, XeSSSrReason::kFailed);
  }
  bool Upscale(plume::RenderCommandList* list, const TemporalInputs& in) override {
    if (!Ready(request_) || in.render_size[0] != request_.render_size[0] ||
        in.render_size[1] != request_.render_size[1] || in.output_size[0] != request_.output_size[0] ||
        in.output_size[1] != request_.output_size[1]) return false;
    void* native = backend::NativeListHandle(list);
    if (!native) return false;
    auto work = frames_->TrackWork();
    if (!work) return false;
    work_[frames_->slot()] = std::move(work);
    if (vulkan_) {
      const auto params = XeSSVulkanExecuteParams<xess_vk_execute_params_t>(in, !dispatched_, VulkanImage);
      if (!params.colorTexture.imageView || !params.velocityTexture.imageView ||
          !params.depthTexture.imageView || !params.outputTexture.imageView) {
        Fail("Vulkan inputs need single-subresource image views");
        return false;
      }
      if (!Succeeded("xessVKExecute", SdkCall(*device_, [&] {
            return api_->xessVKExecute(context_, static_cast<VkCommandBuffer>(native), &params);
          }))) return false;
    } else {
      const auto params = XeSSExecuteParams<xess_d3d12_execute_params_t>(in, !dispatched_,
          [](const plume::RenderTexture* texture) {
            return static_cast<ID3D12Resource*>(backend::NativeTextureHandle(texture));
          });
      if (!Succeeded("xessD3D12Execute", SdkCall(*device_, [&] {
            return api_->xessD3D12Execute(context_, static_cast<ID3D12GraphicsCommandList*>(native), &params);
          }))) return false;
    }
    dispatched_ = true;
    return true;
  }
  void Shutdown() override {
    if (!worker_.joinable()) return;
    worker_.request_stop();
    worker_.join();
    {
      std::lock_guard lock(g_limits_mutex);
      g_limits.clear();
    }
    PublishXeSSProbe(false, false);
  }

 private:
  void PrepareContext(const BackendRequest& request) {
    const SizeQuery query{request.xess_output_scale,
                          {request.xess_guest_size[0], request.xess_guest_size[1]}};
    if (query.scale.none() || !query.guest.width || !query.guest.height) return;
    if (!HasLimitsTable(query.output())) {
      {
        std::lock_guard lock(mutex_);
        pending_ = query;
      }
      wake_.notify_one();
      return;
    }
    if (Status().state != BackendState::kAvailable || !SizeMatches(request)) return;
    Advance(request);
  }

  static bool SizeMatches(const BackendRequest& request) {
    if (request.upscaler != Upscaler::kXeSS) return false;
    const UpscaleExtent output{request.output_size[0], request.output_size[1]};
    const UpscaleExtent guest{request.xess_guest_size[0], request.xess_guest_size[1]};
    const auto sizing = SolveUpscaleSize(request.xess_output_scale, guest, request.upscaler, request.mode,
                                         ReadXeSSInputLimits(output, request.mode));
    return sizing.verdict == UpscaleSizeVerdict::kReady &&
           output == UpscaleSizeAt(request.xess_output_scale, guest) &&
           sizing.render == UpscaleExtent{request.render_size[0], request.render_size[1]};
  }
  bool RetireContext() {
    if (!context_) return true;
    {
      std::lock_guard lock(mutex_);
      ready_.reset();
      no_room_.reset();
    }
    if (!device_->IsLost() && !std::ranges::all_of(work_, FrameWorkSettled)) return false;
    const auto code = SdkCall(*device_, [&] { return api_->xessDestroyContext(context_); });
    context_ = nullptr;
    work_ = {};
    {
      std::lock_guard lock(mutex_);
      status_.context_bytes = 0;
    }
    return Succeeded("xessDestroyContext", code);
  }
  bool Succeeded(const char* call, xess_result_t result) {
    if (result == XESS_RESULT_SUCCESS) return true;
    if (!device_->CheckLost("XeSS-SR")) {
      Fail(std::string(call) + " failed: " + std::to_string(int(result)));
    }
    return false;
  }

  const char* CreateName() const { return vulkan_ ? "xessVKCreateContext" : "xessD3D12CreateContext"; }

  xess_result_t CreateContext(xess_context_handle_t* context) const {
    return SdkCall(*device_, [&] {
      if (vulkan_) {
        return api_->xessVKCreateContext(static_cast<VkInstance>(native_.instance),
            static_cast<VkPhysicalDevice>(native_.physical_device), static_cast<VkDevice>(native_.device), context);
      }
      return api_->xessD3D12CreateContext(static_cast<ID3D12Device*>(native_.device), context);
    });
  }

  xess_result_t InitContext(xess_2d_t output, xess_quality_settings_t quality) const {
    return SdkCall(*device_, [&] {
      if (vulkan_) {
        xess_vk_init_params_t params{};
        params.outputResolution = output;
        params.qualitySetting = quality;
        params.initFlags = kInitFlags;
        return api_->xessVKInit(context_, &params);
      }
      xess_d3d12_init_params_t params{};
      params.outputResolution = output;
      params.qualitySetting = quality;
      params.initFlags = kInitFlags;
      return api_->xessD3D12Init(context_, &params);
    });
  }

  void Advance(const BackendRequest& request) {
    if (Status().failed || device_->IsLost() || Ready(request)) return;
    if (context_ && !(request_ == request) && !RetireContext()) return;
    if (!context_) {
      request_ = request;
      dispatched_ = false;
      initialized_ = false;
      temporary_bytes_.reset();
      retry_room_at_ = {};
      if (!Succeeded(CreateName(), CreateContext(&context_))) return;
      if (!context_) {
        Fail(std::string(CreateName()) + " failed: 0 (no context)");
        return;
      }
      if (!Succeeded(vulkan_ ? "xessVKBuildPipelines" : "xessD3D12BuildPipelines", SdkCall(*device_, [&] {
            return vulkan_ ? api_->xessVKBuildPipelines(context_, VK_NULL_HANDLE, false, kInitFlags)
                           : api_->xessD3D12BuildPipelines(context_, nullptr, false, kInitFlags);
          }))) return;
    }
    if (initialized_) {
      std::lock_guard lock(mutex_);
      ready_ = request;
      return;
    }
    if (std::chrono::steady_clock::now() < retry_room_at_) return;
    const auto code = SdkCall(*device_, [&] { return api_->xessGetPipelineBuildStatus(context_); });
    if (code == XESS_RESULT_ERROR_OPERATION_IN_PROGRESS ||
        !Succeeded("xessGetPipelineBuildStatus", code)) return;
    const xess_2d_t output{request.output_size[0], request.output_size[1]};
    if (!temporary_bytes_) {
      xess_properties_t properties{};
      const auto code = SdkCall(*device_, [&] {
        return api_->xessGetProperties(context_, &output, &properties);
      });
      if (device_->IsLost()) return;
      temporary_bytes_ = properties.tempBufferHeapSize + properties.tempTextureHeapSize;
      if (code != XESS_RESULT_SUCCESS) {
        REXLOG_WARN("[gpu] xess-sr: xessGetProperties returned {}", int(code));
        temporary_bytes_ = 0;
      }
    }
    const uint64_t pixels = uint64_t(request.output_size[0]) * request.output_size[1];
    const uint64_t estimate = *temporary_bytes_ +
        vram_room::ScaledEstimate(persistent_bytes_, measured_pixels_, pixels);
    const auto before = device_->QueryVideoMemory();
    if (!vram_room::HasRoom(before.used, before.budget,
                            vram_room::UpscalerNeed(estimate, request.output_size[0], request.output_size[1]))) {
      retry_room_at_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      std::lock_guard lock(mutex_);
      if (!no_room_) REXLOG_INFO("[gpu] xess-sr: not ready: no room in local video memory");
      no_room_ = request;
      return;
    }
    const auto began = std::chrono::steady_clock::now();
    const auto init = InitContext(output, kXeSSQuality[size_t(request.mode)]);
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began);
    if (ms.count() > 50) REXLOG_WARN("[gpu] xess-sr: Init held the render thread for {:.1f} ms", ms.count());
    if (!Succeeded(vulkan_ ? "xessVKInit" : "xessD3D12Init", init)) return;
    initialized_ = true;
    const auto after = device_->QueryVideoMemory();
    const uint64_t delta = after.used > before.used ? after.used - before.used : 0;
    persistent_bytes_ = delta > *temporary_bytes_ ? delta - *temporary_bytes_ : 0;
    if (!measured_pixels_) {
      REXLOG_INFO("[gpu] xess-sr: Init local memory {} -> {} bytes ({} temporary, {} persistent)",
                  before.used, after.used, *temporary_bytes_, persistent_bytes_);
    }
    measured_pixels_ = pixels;
    REXLOG_INFO("[gpu] xess-sr: context for {} at {}x{} to {}x{}",
                ModeInfoOf(request.upscaler, request.mode).name, request.render_size[0],
                request.render_size[1], request.output_size[0], request.output_size[1]);
    std::lock_guard lock(mutex_);
    ready_ = request;
    no_room_.reset();
    status_.context_bytes = persistent_bytes_ + *temporary_bytes_;
  }

  void EndProbe(std::string reason, XeSSSrReason category = XeSSSrReason::kFailed) {
    REXLOG_INFO("[gpu] xess-sr: not ready: {}", reason);
    {
      std::lock_guard lock(mutex_);
      status_.state = BackendState::kUnavailable;
      status_.reason = std::move(reason);
    }
    PublishXeSSProbe(true, true, false, category);
  }

  void Run(std::stop_token stop, bool once = false) {
    auto& device = *device_;
    if (!native_.device || device.IsLost()) {
      EndProbe("no usable graphics device", XeSSSrReason::kDevice);
      return;
    }
#if defined(LARECOMP_GPU_HAS_VULKAN)
    if (vulkan_ && !xess::VulkanRequirementsEnabled(static_cast<VkDevice>(native_.device))) {
      const auto verdict = xess::StartupStatus()[0].verdict;
      const bool files = verdict == xess::Verdict::kMissing || verdict == xess::Verdict::kWrongFile ||
                         verdict == xess::Verdict::kWrongVersion;
      EndProbe(xess::VulkanRequirementsFailure(), files ? XeSSSrReason::kFiles : XeSSSrReason::kVulkan);
      return;
    }
#endif
    {
      std::lock_guard lock(xess::SrMutex());
      if (device.IsLost()) return;
      api_ = xess::GetSrApi();
    }
    REXLOG_INFO("[gpu] {}", xess::Describe(xess::StartupStatus()));
    if (!api_) {
      const auto verdict = xess::StartupStatus()[0].verdict;
      const bool files = verdict == xess::Verdict::kMissing || verdict == xess::Verdict::kWrongFile ||
                         verdict == xess::Verdict::kWrongVersion;
      EndProbe(xess::StartupStatus()[0].detail, files ? XeSSSrReason::kFiles : XeSSSrReason::kFailed);
      return;
    }
    xess_context_handle_t context = nullptr;
    const auto code = CreateContext(&context);
    if (code != XESS_RESULT_SUCCESS || !context) {
      const auto reason = code == XESS_RESULT_ERROR_UNSUPPORTED_DEVICE ? XeSSSrReason::kDevice :
                          code == XESS_RESULT_ERROR_UNSUPPORTED_DRIVER ? XeSSSrReason::kDriver :
                          code == XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY ? XeSSSrReason::kMemory :
                          XeSSSrReason::kFailed;
      EndProbe(std::string(CreateName()) + " failed: " + std::to_string(int(code)) +
               (context ? "" : " without a context"), reason);
      return;
    }
    const auto destroy = [&](xess_context_handle_t handle) {
      SdkCall(device, [&] { return api_->xessDestroyContext(handle); });
    };
    const std::unique_ptr<std::remove_pointer_t<xess_context_handle_t>, decltype(destroy)>
        owner(context, destroy);
    if (stop.stop_requested() || device.IsLost()) return;
    const auto driver = SdkCall(device, [&] { return api_->xessIsOptimalDriver(context); });
    if (driver != XESS_RESULT_SUCCESS) {
      REXLOG_WARN("[gpu] xess-sr: xessIsOptimalDriver returned {}", int(driver));
    }
    constexpr UpscaleExtent guest{kAssumedScreenWidth, kAssumedScreenHeight};
    for (Scale scale : {Scale{30}, Scale{40}}) {
      if (stop.stop_requested() || device.IsLost()) return;
      QuerySizes(device, *api_, context, {scale, guest});
    }
    std::optional<SizeQuery> initial;
    {
      std::lock_guard lock(mutex_);
      initial = std::exchange(pending_, std::nullopt);
    }
    if (initial && !stop.stop_requested() && !device.IsLost()) QuerySizes(device, *api_, context, *initial);
    if (stop.stop_requested() || device.IsLost()) return;
    {
      std::lock_guard lock(mutex_);
      if (!status_.failed) {
        status_.state = BackendState::kAvailable;
        PublishXeSSProbe(true, true, true);
      }
    }
    if (once) return;
    while (!stop.stop_requested() && !device.IsLost()) {
      std::unique_lock lock(mutex_);
      if (!wake_.wait(lock, stop, [this] { return pending_.has_value(); })) break;
      const SizeQuery query = *std::exchange(pending_, std::nullopt);
      lock.unlock();
      if (!stop.stop_requested() && !device.IsLost()) QuerySizes(device, *api_, context, query);
    }
  }

  mutable std::mutex mutex_;
  std::condition_variable_any wake_;
  std::optional<SizeQuery> pending_;
  BackendStatus status_;
  std::optional<BackendRequest> ready_;
  std::optional<BackendRequest> no_room_;
  std::jthread worker_;
  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  backend::NativeDevice native_;
  bool vulkan_ = false;
  const xess::SrApi* api_ = nullptr;
  xess_context_handle_t context_ = nullptr;
  BackendRequest request_;
  std::array<FrameWork, kFramesInFlight> work_;
  std::optional<uint64_t> temporary_bytes_;
  uint64_t persistent_bytes_ = 0;
  uint64_t measured_pixels_ = 0;
  std::chrono::steady_clock::time_point retry_room_at_;
  bool preparing_ = false;
  bool dispatched_ = false;
  bool initialized_ = false;
};

}  // namespace

std::unique_ptr<TemporalBackend> MakeXeSSSrBackend() {
  return std::make_unique<XeSSSrBackend>();
}

void ProbeXeSSSrHeadless(Device& device) {
  XeSSSrBackend backend;
  backend.ProbeHeadless(device);
}

std::optional<XeSSInputLimits> ReadXeSSInputLimits(UpscaleExtent output, UpscaleMode mode) {
  std::lock_guard lock(g_limits_mutex);
  const auto found = g_limits.find({output.width, output.height});
  if (found == g_limits.end() || size_t(mode) >= found->second.size()) return {};
  return found->second[size_t(mode)];
}

void ClearXeSSGraphicsBindings(plume::RenderCommandList* list) {
  if (ActiveBackend() != Backend::kD3D12) return;
  auto* native = static_cast<ID3D12GraphicsCommandList*>(backend::NativeListHandle(list));
  if (native) native->SetGraphicsRootSignature(nullptr);
}
#else
std::unique_ptr<TemporalBackend> MakeXeSSSrBackend() { return {}; }
void ProbeXeSSSrHeadless(Device&) {
#if defined(_WIN32)
  PublishXeSSProbe(true, true, false, XeSSSrReason::kFiles);
#endif
}
std::optional<XeSSInputLimits> ReadXeSSInputLimits(UpscaleExtent, UpscaleMode) { return {}; }
void ClearXeSSGraphicsBindings(plume::RenderCommandList*) {}
#endif

}  // namespace mcla::gpu

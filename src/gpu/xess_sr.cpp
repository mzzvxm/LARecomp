#include "xess_sr.h"

#include "temporal_backend.h"

#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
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
#include "xess_api.h"
#include "xess_loader.h"
#endif

namespace mcla::gpu {

#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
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
std::mutex g_sdk_mutex;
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
  std::lock_guard lock(g_sdk_mutex);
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

class XeSSSrBackend final : public TemporalBackend {
 public:
  ~XeSSSrBackend() override { Shutdown(); }
  const char* Name() const override { return "XeSS-SR"; }
  void Probe(Device& device, FrameRing&) override {
    {
      std::lock_guard lock(mutex_);
      status_.state = BackendState::kProbing;
    }
    PublishXeSSProbe(true, false);
    device_ = &device;
    native_ = static_cast<ID3D12Device*>(backend::NativeDeviceOf(device.device()).device);
    worker_ = std::jthread([this](std::stop_token stop) { Run(stop); });
  }
  BackendStatus Status() const override {
    std::lock_guard lock(mutex_);
    return status_;
  }
  void Request(const BackendRequest& request) override { Prepare(request); }
  void Prepare(const BackendRequest& request) override {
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
  bool Ready(const BackendRequest& request) const override {
    std::lock_guard lock(mutex_);
    return !status_.failed && ready_ && *ready_ == request;
  }
  bool PreparedReady(const BackendRequest& request) const override { return Ready(request); }
  bool Commit(const BackendRequest& request) override { return Ready(request); }
  void CancelPrepared() override {}
  void Release() override {}
  void Fail(const std::string& reason) override {
    if (device_->IsLost()) return;
    REXLOG_WARN("[gpu] xess-sr: {}", reason);
    std::lock_guard lock(mutex_);
    status_.failed = true;
    status_.reason = reason;
  }
  bool Upscale(plume::RenderCommandList* list, const TemporalInputs& in) override {
    if (!Ready(request_) || in.render_size[0] != request_.render_size[0] ||
        in.render_size[1] != request_.render_size[1] || in.output_size[0] != request_.output_size[0] ||
        in.output_size[1] != request_.output_size[1]) return false;
    auto* native = static_cast<ID3D12GraphicsCommandList*>(backend::NativeListHandle(list));
    const auto params = XeSSExecuteParams<xess_d3d12_execute_params_t>(in, !dispatched_,
        [](const plume::RenderTexture* texture) {
          return static_cast<ID3D12Resource*>(backend::NativeTextureHandle(texture));
        });
    if (!Succeeded("xessD3D12Execute", SdkCall(*device_, [&] {
          return api_->xessD3D12Execute(context_, native, &params);
        }))) return false;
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
  bool Succeeded(const char* call, xess_result_t result) {
    if (result == XESS_RESULT_SUCCESS) return true;
    if (!device_->CheckLost("XeSS-SR")) {
      Fail(std::string(call) + " failed: " + std::to_string(int(result)));
    }
    return false;
  }

  void Advance(const BackendRequest& request) {
    if (Status().failed || device_->IsLost() || Ready(request)) return;
    if (context_ && !(request_ == request)) return;
    if (!context_) {
      request_ = request;
      dispatched_ = false;
      if (!Succeeded("xessD3D12CreateContext", SdkCall(*device_, [&] {
            return api_->xessD3D12CreateContext(native_, &context_);
          }))) return;
      if (!Succeeded("xessD3D12BuildPipelines", SdkCall(*device_, [&] {
            return api_->xessD3D12BuildPipelines(context_, nullptr, false, kInitFlags);
          }))) return;
    }
    const auto code = SdkCall(*device_, [&] { return api_->xessGetPipelineBuildStatus(context_); });
    if (code == XESS_RESULT_ERROR_OPERATION_IN_PROGRESS ||
        !Succeeded("xessGetPipelineBuildStatus", code)) return;
    xess_d3d12_init_params_t params{};
    params.outputResolution = {request.output_size[0], request.output_size[1]};
    params.qualitySetting = kXeSSQuality[size_t(request.mode)];
    params.initFlags = kInitFlags;
    const auto began = std::chrono::steady_clock::now();
    const auto init = SdkCall(*device_, [&] { return api_->xessD3D12Init(context_, &params); });
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began);
    if (ms.count() > 50) REXLOG_WARN("[gpu] xess-sr: Init held the render thread for {:.1f} ms", ms.count());
    if (!Succeeded("xessD3D12Init", init)) return;
    REXLOG_INFO("[gpu] xess-sr: context for {} at {}x{} to {}x{}",
                ModeInfoOf(request.upscaler, request.mode).name, request.render_size[0],
                request.render_size[1], request.output_size[0], request.output_size[1]);
    std::lock_guard lock(mutex_);
    ready_ = request;
  }

  void EndProbe(std::string reason) {
    REXLOG_INFO("[gpu] xess-sr: not ready: {}", reason);
    {
      std::lock_guard lock(mutex_);
      status_.state = BackendState::kUnavailable;
      status_.reason = std::move(reason);
    }
    PublishXeSSProbe(true, true);
  }

  void Run(std::stop_token stop) {
    auto& device = *device_;
    if (!native_ || device.IsLost()) {
      EndProbe("no usable D3D12 device");
      return;
    }
    {
      std::lock_guard lock(g_sdk_mutex);
      if (device.IsLost()) return;
      api_ = xess::GetSrApi();
    }
    if (!api_) {
      EndProbe(xess::StartupStatus()[0].detail);
      return;
    }
    xess_context_handle_t context = nullptr;
    const auto code = SdkCall(device, [&] { return api_->xessD3D12CreateContext(native_, &context); });
    if (code != XESS_RESULT_SUCCESS || !context) {
      EndProbe("xessD3D12CreateContext returned " + std::to_string(int(code)) +
               (context ? "" : " without a context"));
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
      status_.state = BackendState::kAvailable;
    }
    PublishXeSSProbe(true, true);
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
  std::jthread worker_;
  Device* device_ = nullptr;
  ID3D12Device* native_ = nullptr;
  const xess::SrApi* api_ = nullptr;
  xess_context_handle_t context_ = nullptr;
  BackendRequest request_;
  bool dispatched_ = false;
};

}  // namespace

std::unique_ptr<TemporalBackend> MakeXeSSSrBackend() {
  return std::make_unique<XeSSSrBackend>();
}

std::optional<XeSSInputLimits> ReadXeSSInputLimits(UpscaleExtent output, UpscaleMode mode) {
  std::lock_guard lock(g_limits_mutex);
  const auto found = g_limits.find({output.width, output.height});
  if (found == g_limits.end() || size_t(mode) >= found->second.size()) return {};
  return found->second[size_t(mode)];
}
#else
std::unique_ptr<TemporalBackend> MakeXeSSSrBackend() { return {}; }
std::optional<XeSSInputLimits> ReadXeSSInputLimits(UpscaleExtent, UpscaleMode) { return {}; }
#endif

}  // namespace mcla::gpu

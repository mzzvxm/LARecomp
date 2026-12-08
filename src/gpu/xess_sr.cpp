#include "xess_sr.h"

#include "temporal_backend.h"

#if defined(LARECOMP_XESS_ENABLED) && defined(LARECOMP_GPU_HAS_D3D12)
#include <array>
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

void QuerySizes(const xess::SrApi& api, xess_context_handle_t context, const SizeQuery& query) {
  const UpscaleExtent size = query.output();
  if (HasLimitsTable(size)) return;
  const xess_2d_t output{size.width, size.height};
  LimitsTable table;
  for (const auto& entry : upscale_modes::kXeSSModes) {
    const auto index = size_t(entry.mode);
    xess_2d_t optimal{}, minimum{}, maximum{};
    const auto code = api.xessGetOptimalInputResolution(
        context, &output, kXeSSQuality[index], &optimal, &minimum, &maximum);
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

class XeSSSrStub final : public TemporalBackend {
 public:
  ~XeSSSrStub() override { Shutdown(); }
  const char* Name() const override { return "XeSS-SR"; }
  void Probe(Device& device, FrameRing&) override {
    {
      std::lock_guard lock(mutex_);
      status_.state = BackendState::kProbing;
    }
    PublishXeSSProbe(true, false);
    auto* native = static_cast<ID3D12Device*>(backend::NativeDeviceOf(device.device()).device);
    worker_ = std::jthread([this, native, &device](std::stop_token stop) { Run(stop, device, native); });
  }
  BackendStatus Status() const override {
    std::lock_guard lock(mutex_);
    return status_;
  }
  void Request(const BackendRequest& request) override { Prepare(request); }
  void Prepare(const BackendRequest& request) override {
    const SizeQuery query{request.xess_output_scale,
                          {request.xess_guest_size[0], request.xess_guest_size[1]}};
    if (query.scale.none() || !query.guest.width || !query.guest.height ||
        HasLimitsTable(query.output())) return;
    {
      std::lock_guard lock(mutex_);
      pending_ = query;
    }
    wake_.notify_one();
  }
  bool Ready(const BackendRequest& request) const override {
    if (request.upscaler != Upscaler::kXeSS) return false;
    const UpscaleExtent output{request.output_size[0], request.output_size[1]};
    const UpscaleExtent guest{request.xess_guest_size[0], request.xess_guest_size[1]};
    const auto sizing = SolveUpscaleSize(request.xess_output_scale, guest, request.upscaler, request.mode,
                                         ReadXeSSInputLimits(output, request.mode));
    return sizing.verdict == UpscaleSizeVerdict::kReady &&
           output == UpscaleSizeAt(request.xess_output_scale, guest) &&
           sizing.render == UpscaleExtent{request.render_size[0], request.render_size[1]} &&
           Status().state == BackendState::kAvailable;
  }
  bool PreparedReady(const BackendRequest& request) const override { return Ready(request); }
  bool Commit(const BackendRequest& request) override { return Ready(request); }
  void CancelPrepared() override {}
  void Release() override {}
  void Fail(const std::string&) override {}
  bool Upscale(plume::RenderCommandList*, const TemporalInputs&) override { return false; }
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
  void EndProbe(std::string reason) {
    REXLOG_INFO("[gpu] xess-sr: not ready: {}", reason);
    {
      std::lock_guard lock(mutex_);
      status_.state = BackendState::kUnavailable;
      status_.reason = std::move(reason);
    }
    PublishXeSSProbe(true, true);
  }

  void Run(std::stop_token stop, const Device& device, ID3D12Device* native) {
    if (!native || device.IsLost()) {
      EndProbe("no usable D3D12 device");
      return;
    }
    const auto* api = xess::GetSrApi();
    if (!api) {
      EndProbe(xess::StartupStatus()[0].detail);
      return;
    }
    xess_context_handle_t context = nullptr;
    const auto code = api->xessD3D12CreateContext(native, &context);
    if (code != XESS_RESULT_SUCCESS || !context) {
      EndProbe("xessD3D12CreateContext returned " + std::to_string(int(code)) +
               (context ? "" : " without a context"));
      return;
    }
    const std::unique_ptr<std::remove_pointer_t<xess_context_handle_t>,
                          decltype(api->xessDestroyContext)> owner(context, api->xessDestroyContext);
    if (stop.stop_requested() || device.IsLost()) return;
    const auto driver = api->xessIsOptimalDriver(context);
    if (driver != XESS_RESULT_SUCCESS) {
      REXLOG_WARN("[gpu] xess-sr: xessIsOptimalDriver returned {}", int(driver));
    }
    constexpr UpscaleExtent guest{kAssumedScreenWidth, kAssumedScreenHeight};
    for (Scale scale : {Scale{30}, Scale{40}}) {
      if (stop.stop_requested() || device.IsLost()) return;
      QuerySizes(*api, context, {scale, guest});
    }
    std::optional<SizeQuery> initial;
    {
      std::lock_guard lock(mutex_);
      initial = std::exchange(pending_, std::nullopt);
    }
    if (initial && !stop.stop_requested() && !device.IsLost()) QuerySizes(*api, context, *initial);
    if (stop.stop_requested() || device.IsLost()) return;
    EndProbe("dispatch is not implemented");
    while (!stop.stop_requested() && !device.IsLost()) {
      std::unique_lock lock(mutex_);
      if (!wake_.wait(lock, stop, [this] { return pending_.has_value(); })) break;
      const SizeQuery query = *std::exchange(pending_, std::nullopt);
      lock.unlock();
      if (!stop.stop_requested() && !device.IsLost()) QuerySizes(*api, context, query);
    }
  }

  mutable std::mutex mutex_;
  std::condition_variable_any wake_;
  std::optional<SizeQuery> pending_;
  BackendStatus status_;
  std::jthread worker_;
};

}  // namespace

std::unique_ptr<TemporalBackend> MakeXeSSSrBackend() {
  return std::make_unique<XeSSSrStub>();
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

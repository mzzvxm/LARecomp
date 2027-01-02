// MCLA GPU renderer -- HDR10 output: the settings and the display's levels. See hdr.h.
//
// The display is read as the ReXGlue fork of this game's HDR output reads it (DXGI
// IDXGIOutput6::GetDesc1 for the colour space and the peak, DisplayConfig's SDR white level for
// the SDR content brightness), found from the window's monitor over all adapters.

#include "hdr.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cwchar>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "gpu.h"
#include "hdr_display_query_rules.h"
#include "settings/immortal.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dxgi1_6.h>
#include <wrl/client.h>

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")
#elif defined(__APPLE__)
#include <plume_apple.h>
#endif


namespace mcla::gpu {

namespace {

enum class Mode : uint8_t { kOff, kAuto, kOn };

// What the poll found, as atomics: the render thread and the menu read them, the poll thread
// writes them.
struct DisplayState {
  std::atomic<bool> known{false};
  std::atomic<bool> hdr_enabled{false};
  std::atomic<float> peak_nits{0.0f};        // 0: not reported
  std::atomic<float> full_frame_nits{0.0f};  // 0: not reported
  std::atomic<float> min_nits{0.0f};
  std::atomic<float> sdr_white_nits{0.0f};   // 0: not reported
};

struct DisplayInfo {
  bool known = false;
  bool hdr_enabled = false;
  float peak_nits = 0.0f;
  float full_frame_nits = 0.0f;
  float min_nits = 0.0f;
  float sdr_white_nits = 0.0f;
  uintptr_t monitor = 0;
};

// What AUTO falls back to when the display reports nothing usable.
constexpr float kFallbackPeakNits = 1000.0f;
constexpr float kFallbackPaperWhiteNits = 200.0f;

DisplayState g_display;
std::atomic<bool> g_active{false};
std::atomic<bool> g_decided{false};  // SetActive ran
// The setting, read by the render thread at each frame boundary (SyncMode) and by Start; the poll
// thread only asks whether it is off. `g_mode_text` is the cvar text it was parsed from.
std::atomic<Mode> g_mode{Mode::kOff};
std::atomic<bool> g_sdr_transport_eligible{false};
std::atomic<float> g_last_confirmed_sdr_white{0.0f};
std::string& g_mode_text = larecomp::Leak<std::string>();
#if defined(_WIN32)
HWND g_window = nullptr;
#elif defined(__APPLE__)
void* g_window = nullptr;
#endif
std::thread& g_thread = larecomp::Leak<std::thread>();
std::mutex g_mutex;
std::condition_variable g_cv;
bool g_stop = false;  // g_mutex
// Poll() runs on the poll thread each second and on the render thread when the setting leaves off;
// this guards the debounce below.
std::mutex g_poll_mutex;
// A change of what the display says (readable or not, HDR on or off) is published once two polls in
// a row agree (g_poll_mutex): a display that flickers through a mode change does not rebuild the
// swap chain twice.
bool g_candidate_seen = false;
bool g_candidate_known = false;
bool g_candidate_hdr = false;
bool g_candidate_white = false;
uintptr_t g_candidate_monitor = 0;
uintptr_t g_display_monitor = 0;  // g_poll_mutex

struct OutputRequest {
  PresentOutput output;
  Mode mode;
  bool known;
  bool desktop_hdr;
  uintptr_t monitor;
  bool operator==(const OutputRequest&) const = default;
};
OutputRequest g_attempt{};
std::optional<OutputRequest> g_refused;

Mode ParseMode(const std::string& value) {
  if (value == "on") {
    return Mode::kOn;
  }
  return value == "auto" ? Mode::kAuto : Mode::kOff;
}

const char* ModeName(Mode mode) {
  return mode == Mode::kOn ? "on" : (mode == Mode::kAuto ? "auto" : "off");
}

#if defined(_WIN32)

using Microsoft::WRL::ComPtr;

// The SDR content brightness of the display whose GDI name is `device_name`, in nits; 0 when
// Windows does not report it. DisplayConfig gives it in thousandths of 80 nits.
float ReadSdrWhiteNits(const wchar_t* device_name) {
  const auto paths = hdr::QueryActiveDisplayPaths<DISPLAYCONFIG_PATH_INFO, DISPLAYCONFIG_MODE_INFO>(
      [](UINT32& path_count, UINT32& mode_count) {
        return GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
      },
      [](UINT32& path_count, DISPLAYCONFIG_PATH_INFO* paths, UINT32& mode_count,
         DISPLAYCONFIG_MODE_INFO* modes) {
        return QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths, &mode_count, modes, nullptr);
      },
      LONG(ERROR_SUCCESS), LONG(ERROR_INSUFFICIENT_BUFFER));
  for (const auto& path : paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
        std::wcscmp(source.viewGdiDeviceName, device_name) != 0) {
      continue;
    }
    DISPLAYCONFIG_SDR_WHITE_LEVEL white = {};
    white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
    white.header.size = sizeof(white);
    white.header.adapterId = path.targetInfo.adapterId;
    white.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS) {
      return float(white.SDRWhiteLevel) * (80.0f / 1000.0f);
    }
    return 0.0f;
  }
  return 0.0f;
}

// The display the window is mostly on, found by its monitor over every adapter's outputs: the
// swap chain's own adapter may not be the one the display hangs off (cross-adapter presentation).
bool ReadDisplay(HWND window, DisplayInfo& out) {
  const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  if (!monitor) {
    return false;
  }
  out.monitor = reinterpret_cast<uintptr_t>(monitor);
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    return false;
  }
  for (UINT a = 0;; ++a) {
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapters1(a, &adapter)) || !adapter) {
      break;
    }
    for (UINT o = 0;; ++o) {
      ComPtr<IDXGIOutput> output;
      if (FAILED(adapter->EnumOutputs(o, &output)) || !output) {
        break;
      }
      ComPtr<IDXGIOutput6> output6;
      DXGI_OUTPUT_DESC1 desc = {};
      if (FAILED(output.As(&output6)) || !output6 || FAILED(output6->GetDesc1(&desc)) ||
          desc.Monitor != monitor) {
        continue;
      }
      out.known = true;
      out.hdr_enabled = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
      out.peak_nits = desc.MaxLuminance;
      out.full_frame_nits = desc.MaxFullFrameLuminance;
      out.min_nits = desc.MinLuminance;
      out.sdr_white_nits = ReadSdrWhiteNits(desc.DeviceName);
      return true;
    }
  }
  return false;
}

#endif  // _WIN32

// Whether the setting stands for HDR when the display says `display_hdr`.
bool WantsHdr(Mode mode, bool display_known, bool display_hdr) {
  return mode == Mode::kOn || (mode == Mode::kAuto && display_known && display_hdr);
}

// Reads the display and publishes it; logs what changed. `immediate`: what it says is published at
// once (the first answer, or a setting that has just left off); otherwise a change of its state
// waits for the next poll to say the same, a second later.
void Poll(bool immediate) {
  DisplayInfo info;
#if defined(_WIN32)
  if (g_window) {
    ReadDisplay(g_window, info);
  }
#elif defined(__APPLE__)
  {
    const auto apple = plume::queryAppleDisplayHdrInfo(g_window);
    info.known = apple.known;
    info.hdr_enabled = apple.hdrEnabled;
    info.peak_nits = apple.peakNits;
    info.full_frame_nits = apple.fullFrameNits;
    info.min_nits = apple.minNits;
    info.sdr_white_nits = apple.sdrWhiteNits;
    info.monitor = apple.displayId;
  }
#endif
  std::unique_lock lock(g_poll_mutex);
  const bool known_before = g_display.known.load();
  const bool hdr_before = g_display.hdr_enabled.load();
  const bool hdr_enabled = info.hdr_enabled;
  // CHECK: move between HDR and SDR monitors and vary Windows SDR white with the game in SDR.
  const bool follow_monitor = g_sdr_transport_eligible.load() && g_mode.load() == Mode::kOff;
  const bool white_valid = ValidDesktopSdrWhite(info.sdr_white_nits);
  if (!immediate && known_before &&
      (!info.known || hdr_enabled != hdr_before ||
       (follow_monitor && (info.monitor != g_display_monitor ||
                           white_valid != ValidDesktopSdrWhite(g_display.sdr_white_nits.load()))))) {
    // A display that was readable now says another thing: believed at the second read in a row.
    if (!(g_candidate_seen && g_candidate_known == info.known && g_candidate_hdr == hdr_enabled &&
          (!follow_monitor ||
           (g_candidate_monitor == info.monitor && g_candidate_white == white_valid)))) {
      g_candidate_seen = true;
      g_candidate_known = info.known;
      g_candidate_hdr = hdr_enabled;
      g_candidate_monitor = info.monitor;
      g_candidate_white = white_valid;
      return;
    }
  }
  g_candidate_seen = false;
  g_display_monitor = info.monitor;
  const bool changed = info.known != known_before || hdr_enabled != hdr_before ||
                       info.peak_nits != g_display.peak_nits.load() ||
                       info.sdr_white_nits != g_display.sdr_white_nits.load();
  g_display.known.store(info.known);
  g_display.hdr_enabled.store(hdr_enabled);
  g_display.peak_nits.store(info.peak_nits);
  g_display.full_frame_nits.store(info.full_frame_nits);
  g_display.min_nits.store(info.min_nits);
  g_display.sdr_white_nits.store(info.sdr_white_nits);
  if (info.known && hdr_enabled && white_valid) {
    g_last_confirmed_sdr_white.store(info.sdr_white_nits);
  }
  lock.unlock();
  if (!changed) {
    return;
  }
  if (info.known) {
    REXLOG_INFO("[gpu] hdr: the window's display reports HDR {}, peak {:.0f} nits, full frame "
                "{:.0f} nits, black {:.4f} nits, SDR white {:.0f} nits",
                hdr_enabled ? "on" : "off", info.peak_nits, info.full_frame_nits, info.min_nits,
                info.sdr_white_nits);
  } else {
    REXLOG_INFO("[gpu] hdr: the window's display could not be read; AUTO levels use {:.0f} nits "
                "paper white and {:.0f} nits peak",
                kFallbackPaperWhiteNits, kFallbackPeakNits);
  }
  // Windows' HDR switch moved after the swap chain was made. With auto the renderer follows it at
  // its next frame boundary (SwitchWanted); on keeps what it was asked for.
  if (g_decided.load() && info.known && hdr_enabled != hdr_before &&
      g_mode.load() == Mode::kOn && g_active.load() && !hdr_enabled) {
    REXLOG_INFO("[gpu] hdr: Windows HDR was turned off for this display; mcla_gpu_hdr = on keeps "
                "the HDR10 output (auto follows Windows)");
  }
}

void PollLoop() {
  std::unique_lock<std::mutex> lock(g_mutex);
  while (!g_stop) {
    lock.unlock();
    if (g_mode.load() != Mode::kOff || g_active.load() || g_sdr_transport_eligible.load()) {
      Poll(false);
    }
    lock.lock();
    // Windows does not reliably announce a change of the SDR content brightness: ask each second.
    g_cv.wait_for(lock, std::chrono::seconds(1), [] { return g_stop; });
  }
}

// Read the display immediately when either setting starts to depend on it.
void SyncMode(bool sdr_transport_eligible) {
  const bool previous = g_sdr_transport_eligible.load();
  g_sdr_transport_eligible.store(sdr_transport_eligible);
  if (previous != sdr_transport_eligible && g_refused &&
      !UsesNativeHdr(g_refused->output)) {
    g_refused.reset();
  }
  const std::string& text = larecomp::settings::mcla_gpu_hdr.Get();
  const Mode before = g_mode.load();
  if (text != g_mode_text) {
    g_mode_text = text;
    g_mode.store(ParseMode(text));
  }
  if (before == Mode::kOff && (g_mode.load() != Mode::kOff ||
                              (!previous && sdr_transport_eligible))) {
    Poll(true);  // the display's state is wanted now, not at the poll's next second
  }
}

OutputRequest ReadOutputRequest() {
  const Mode mode = g_mode.load();
  const bool eligible = g_sdr_transport_eligible.load();
  // Read the transport inputs from the same completed display poll.
  std::unique_lock lock(g_poll_mutex, std::defer_lock);
  if (eligible) {
    lock.lock();
  }
  const bool known = g_display.known.load();
  const bool desktop_hdr = g_display.hdr_enabled.load();
  const bool native = WantsHdr(mode, known, desktop_hdr);
  const auto output = SelectPresentOutput(native, eligible, known, desktop_hdr,
                                          g_display.sdr_white_nits.load());
  return {output, mode, known, desktop_hdr,
          UsesSdrTransport(output) ? g_display_monitor : 0};
}

}  // namespace

namespace hdr {

void Start(plume::RenderWindow window, bool sdr_transport_eligible) {
  Stop();
  g_active.store(false);
  g_decided.store(false);
  g_refused.reset();
  g_last_confirmed_sdr_white.store(0.0f);
  g_sdr_transport_eligible.store(sdr_transport_eligible);
  g_mode_text = larecomp::settings::mcla_gpu_hdr.Get();
  g_mode.store(ParseMode(g_mode_text));
#if defined(_WIN32)
  g_window = window;
#elif defined(__APPLE__)
  g_window = window.window;
#else
  (void)window;
  if (g_mode.load() != Mode::kOff) {
    REXLOG_INFO("[gpu] hdr: the display's levels are only read on Windows; AUTO levels use the "
                "fallbacks");
  }
#endif
  if (g_mode.load() != Mode::kOff || sdr_transport_eligible) {
    Poll(true);  // the first answer is there before the swap chain asks
  }
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_stop = false;
  }
  // Either mode can be enabled later. The poll thread sleeps while both are off.
  g_thread = std::thread(PollLoop);
}

void Stop() {
  if (!g_thread.joinable()) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_stop = true;
  }
  g_cv.notify_all();
  g_thread.join();
}

PresentOutput Wanted() {
  g_attempt = ReadOutputRequest();
  if (g_attempt.mode == Mode::kAuto && g_attempt.output == PresentOutput::kSdr) {
    REXLOG_INFO("[gpu] hdr: auto: {}; SDR", g_attempt.known
                    ? "Windows HDR is off for the display the window is on"
                    : "the window's display state is not known");
  }
  return g_attempt.output;
}

void SetActive(PresentOutput wanted, PresentOutput actual) {
  SwitchDone(wanted, actual);
  const Mode mode = g_mode.load();
  if (mode == Mode::kOff) {
    return;
  }
  const HdrLevels levels = Levels();
  REXLOG_INFO("[gpu] hdr: {} (mcla_gpu_hdr = {}), paper white {:.0f} nits, peak {:.0f} nits",
              UsesNativeHdr(actual) ? "HDR10 output on" : "SDR output", ModeName(mode), levels.white,
              levels.peak);
}

bool SwitchWanted(PresentOutput current, bool sdr_transport_eligible, PresentOutput& desired,
                  std::string& why) {
  SyncMode(sdr_transport_eligible);
  const OutputRequest request = ReadOutputRequest();
  if (g_refused && *g_refused != request && UsesSdrTransport(g_refused->output)) {
    g_refused.reset();
  }
  if (request.output == current || g_refused == request) {
    return false;
  }
  g_attempt = request;
  desired = request.output;
  why = std::string("mcla_gpu_hdr = ") + ModeName(request.mode);
  if (UsesSdrTransport(current) || UsesSdrTransport(desired)) {
    why += ", windowed Vulkan SDR transport";
  } else if (request.mode == Mode::kAuto) {
    why += UsesNativeHdr(desired) ? ", Windows HDR is on for the display"
                                  : ", Windows HDR is off for the display";
  }
  return true;
}

void SwitchDone(PresentOutput wanted, PresentOutput actual) {
  g_active.store(UsesNativeHdr(actual), std::memory_order_release);
  g_decided.store(true);
  if (wanted != actual) {
    g_refused = g_attempt;
  } else {
    g_refused.reset();
  }
}

bool Active() {
  return g_active.load(std::memory_order_acquire);
}

float DesktopSdrWhite() {
  return g_last_confirmed_sdr_white.load();
}

AutoLevels Auto() {
  AutoLevels levels;
  const float peak = g_display.peak_nits.load();
  const float white = g_display.sdr_white_nits.load();
  levels.from_display = g_display.known.load();
  if (peak >= 80.0f) {
    levels.peak = peak;
  }
  if (white >= 40.0f) {
    levels.paper_white = white;
  }
  return levels;
}

HdrLevels Levels() {
  const AutoLevels automatic = Auto();
  const double peak_setting = larecomp::settings::mcla_gpu_hdr_peak_nits.Get();
  const double white_setting = larecomp::settings::mcla_gpu_hdr_paper_white_nits.Get();
  HdrLevels levels;
  levels.peak = peak_setting > 0.0 ? std::clamp(float(peak_setting), 80.0f, 10000.0f)
                                   : automatic.peak;
  levels.white = white_setting > 0.0 ? std::clamp(float(white_setting), 20.0f, 10000.0f)
                                     : automatic.paper_white;
  // White above the peak would only be the roll-off's work.
  levels.white = std::min(levels.white, levels.peak);
  levels.knee = 0.75f * levels.peak;
  levels.flags = larecomp::settings::mcla_gpu_hdr_test_pattern.Get() ? kHdrFlagTestPattern : 0u;
  return levels;
}

plume::RenderHdrMetadata Metadata(float sdr_white) {
  const float peak = sdr_white > 0.0f ? sdr_white : Levels().peak;
  const float full_frame = g_display.full_frame_nits.load();
  plume::RenderHdrMetadata metadata;
  metadata.maxMasteringLuminance = peak;
  metadata.minMasteringLuminance = g_display.min_nits.load();
  metadata.maxContentLightLevel = peak;
  metadata.maxFrameAverageLightLevel = full_frame > 0.0f ? std::min(full_frame, peak) : 0.0f;
  return metadata;
}

}  // namespace hdr

// gpu.h: for the pause menu.
bool HdrOutputActive() {
  return hdr::Active();
}

float HdrAutoPaperWhiteNits() {
  return hdr::Auto().paper_white;
}

float HdrAutoPeakNits() {
  return hdr::Auto().peak;
}

}  // namespace mcla::gpu

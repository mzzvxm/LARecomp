// MCLA GPU renderer -- the temporal upscaler backends: the player's settings and the names. See
// temporal_backend.h.

#include "temporal_backend.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "upscale_modes.h"
#include "upscaler_load_policy.h"

namespace mcla::gpu {

bool UpscalerDebugView(Upscaler upscaler) {
  return (upscaler == Upscaler::kFsr31 || upscaler == Upscaler::kFsr4) &&
         larecomp::settings::mcla_gpu_fsr_debug_view.Get();
}

namespace {

// Packed for one atomic: bit 0 probed, 1 fsr31, 2 fsr4.
std::atomic<uint32_t> g_availability{0};
// DLSS: bit 0 probed, 1 dlss, 2 needs setup, 3 after restart.
std::atomic<uint32_t> g_dlss_availability{0};
std::atomic<uint32_t> g_xess_probe{0};  // bit 0 enabled, bit 1 ended
std::atomic<uint32_t> g_xess_modes{0};  // 7 refused bits, 7 pending bits, then known
#if defined(__APPLE__)
std::atomic<uint32_t> g_metalfx{0};
std::atomic<UpscaleMode> g_metalfx_startup_sizing_mode{UpscaleMode::kNativeAa};
std::atomic<UpscaleMode> g_metalfx_auto_mode{UpscaleMode::kNativeAa};
std::atomic<int> g_metalfx_auto_fps{0};
#endif
// DLSS: the modes that cannot run at the output size (bit i = UpscaleMode i).
std::atomic<uint32_t> g_dlss_refused{0};
std::atomic<Upscaler> g_running{Upscaler::kOff};
std::atomic<Upscaler> g_kept{Upscaler::kOff};
std::atomic<bool> g_switching{false};
std::atomic<bool> g_no_room{false};

}  // namespace

// The words, the mode tables and the parses are upscale_modes.h's (pure, upscale_modes_test.cpp); these keep the names the renderer uses.
const char* UpscalerCvarValue(Upscaler upscaler) {
  return upscale_modes::CvarValue(upscaler);
}

const char* UpscalerName(Upscaler upscaler) {
  return upscale_modes::Name(upscaler);
}

bool ParseUpscaler(std::string_view text, Upscaler* out) {
  return upscale_modes::ParseUpscaler(text, out);
}

const ModeInfo& ModeInfoOf(Upscaler upscaler, UpscaleMode mode) {
  return upscale_modes::InfoOf(upscaler, mode);
}

bool ParseUpscaleMode(std::string_view text, UpscaleMode* out) {
  return upscale_modes::ParseMode(text, out);
}

bool ModeRuns(Upscaler upscaler, UpscaleMode mode) {
  return upscale_modes::Runs(upscaler, mode);
}

UpscaleMode SavedUpscaleMode(Upscaler upscaler) {
  using namespace larecomp::settings;
  std::string mode;
  switch (upscaler) {
    case Upscaler::kFsr31: mode = mcla_gpu_fsr31_mode.Get(); break;
    case Upscaler::kFsr4: mode = mcla_gpu_fsr4_mode.Get(); break;
    case Upscaler::kDlss: mode = mcla_gpu_dlss_mode.Get(); break;
    case Upscaler::kXeSS: mode = mcla_gpu_xess_mode.Get(); break;
#if defined(__APPLE__)
    case Upscaler::kMetalFx: mode = mcla_gpu_metalfx_mode.Get(); break;
#endif
    default: return UpscaleMode::kNativeAa;
  }
#if defined(__APPLE__)
  if (upscaler == Upscaler::kMetalFx && upscale_modes::Lower(mode) == "auto")
    return g_metalfx_auto_mode.load(std::memory_order_acquire);
#endif
  UpscaleMode parsed = UpscaleMode::kNativeAa;
  ParseUpscaleMode(mode, &parsed);
  return ModeRuns(upscaler, parsed) ? parsed : UpscaleMode::kNativeAa;
}

UpscalerSettings ReadUpscalerSettings() {
  UpscalerSettings out;
  ParseUpscaler(larecomp::settings::mcla_gpu_upscaler.Get(), &out.upscaler);
  out.mode = SavedUpscaleMode(out.upscaler);
  out.sharpness = float(std::clamp(larecomp::settings::mcla_gpu_upscaler_sharpness.Get(), 0.0, 1.0));
  return out;
}

void PublishUpscalerAvailability(bool probed, bool fsr31, bool fsr4) {
  g_availability.store(uint32_t(probed) | uint32_t(fsr31) << 1 | uint32_t(fsr4) << 2,
                       std::memory_order_relaxed);
}

void PublishDlssAvailability(bool probed, bool dlss, bool needs_setup, bool after_restart) {
  g_dlss_availability.store(uint32_t(probed) | uint32_t(dlss) << 1 | uint32_t(needs_setup) << 2 |
                                uint32_t(after_restart) << 3,
                            std::memory_order_relaxed);
}

void PublishDlssRefusedModes(uint32_t refused) {
  g_dlss_refused.store(refused, std::memory_order_relaxed);
}

void PublishXeSSProbe(bool enabled, bool probed, bool available, XeSSSrReason reason) {
  g_xess_probe.store(uint32_t(enabled) | uint32_t(probed) << 1 | uint32_t(available) << 2 | uint32_t(reason) << 3,
                     std::memory_order_release);
}

void PublishXeSSModeVerdicts(bool known, uint32_t refused, uint32_t pending) {
  g_xess_modes.store((refused & 127u) | ((pending & 127u) << 7) | (uint32_t(known) << 14),
                     std::memory_order_release);
}

void PublishRunningUpscaler(Upscaler running) {
  g_running.store(running, std::memory_order_relaxed);
}

void PublishKeptUpscaler(Upscaler kept) {
  g_kept.store(kept, std::memory_order_relaxed);
}

void PublishUpscalerSwitching(bool switching) {
  g_switching.store(switching, std::memory_order_relaxed);
}

void PublishUpscalerNoRoom(bool no_room) {
  g_no_room.store(no_room, std::memory_order_relaxed);
}

#if defined(__APPLE__)
void PublishMetalFxStartupSizingMode(UpscaleMode mode) {
  g_metalfx_startup_sizing_mode.store(mode, std::memory_order_release);
}
void PublishMetalFxAutoMode(UpscaleMode mode) {
  g_metalfx_auto_mode.store(mode, std::memory_order_release);
}
void PublishMetalFxAutoFps(int fps) {
  g_metalfx_auto_fps.store(fps, std::memory_order_release);
}
int32_t MetalFxAutoFpsLimit(int32_t other_limit) {
  const int fps = g_metalfx_auto_fps.load(std::memory_order_acquire);
  if (fps <= 0) return other_limit;
  return other_limit > 0 ? std::min(other_limit, fps) : fps;
}

void PublishMetalFxAvailability(bool probed, bool available, uint32_t modes) {
  g_metalfx.store(uint32_t(probed) | (uint32_t(available) << 1) | ((modes & 31u) << 2), std::memory_order_release);
}
#endif

UpscalerAvailability GetUpscalerAvailability() {
  const uint32_t v = g_availability.load(std::memory_order_relaxed);
  UpscalerAvailability a;
#if defined(__APPLE__)
  const uint32_t metal = g_metalfx.load(std::memory_order_acquire);
  a.metalfx_probed = (metal & 1u) != 0;
  a.metalfx = (metal & 2u) != 0;
  a.metalfx_modes = (metal >> 2) & 31u;
  a.metalfx_auto_fps = g_metalfx_auto_fps.load(std::memory_order_acquire);
  a.metalfx_auto_chosen = a.metalfx_auto_fps > 0;
  a.metalfx_auto_mode = g_metalfx_auto_mode.load(std::memory_order_acquire);
#endif
  a.probed = (v & 1u) != 0;
  a.fsr31 = (v & 2u) != 0;
  a.fsr4 = (v & 4u) != 0;
  const uint32_t d = g_dlss_availability.load(std::memory_order_relaxed);
  a.dlss_probed = (d & 1u) != 0;
  a.dlss = (d & 2u) != 0;
  a.dlss_needs_setup = (d & 4u) != 0;
  a.dlss_after_restart = (d & 8u) != 0;
  const uint32_t xess = g_xess_probe.load(std::memory_order_acquire);
  a.xess_probe_enabled = (xess & 1u) != 0;
  a.xess_probed = (xess & 2u) != 0;
  a.xess_available = (xess & 4u) != 0;
  a.xess_reason = XeSSSrReason(xess >> 3);
  const uint32_t modes = g_xess_modes.load(std::memory_order_acquire);
  a.xess_modes_known = (modes & (1u << 14)) != 0;
  a.xess_modes_refused = modes & 127u;
  a.xess_modes_pending = (modes >> 7) & 127u;
  a.dlss_modes_refused = g_dlss_refused.load(std::memory_order_relaxed);
  a.running = g_running.load(std::memory_order_relaxed);
  a.kept = g_kept.load(std::memory_order_relaxed);
  a.switching = g_switching.load(std::memory_order_relaxed);
  a.no_room = g_no_room.load(std::memory_order_relaxed);
  return a;
}

namespace {
upscaler_load::Interest g_interest;
}  // namespace

bool UpscalerLazyLoad() {
  return larecomp::settings::mcla_gpu_upscaler_lazy_load.Get();
}

void NoteUpscalerInterest(const char* why) {
  if (g_interest.Noted()) {
    return;  // the common case: the pause menu asks on every draw of its row
  }
  if (g_interest.Note()) {
    REXLOG_INFO("[gpu] upscalers: {}: the DLSS warm-up (Streamline's start and one feature per mode, "
                "in the background; D3D12 on an RTX card only) is allowed to begin{}",
                why ? why : "interest noted",
                UpscalerLazyLoad() ? "" : " (mcla_gpu_upscaler_lazy_load is off: it began without "
                                          "waiting for this)");
  }
}

bool UpscalerInterestNoted() {
  return g_interest.Noted();
}

namespace {

// The startup decision, encoded by PackStartUpscale.
std::atomic<uint32_t> g_start_upscale{0};

void DecideStartUpscale() {
  Upscaler chosen = Upscaler::kOff;
  ParseUpscaler(larecomp::settings::mcla_gpu_upscaler.Get(), &chosen);
  bool probed = false;
  bool runs = false;
  const bool xess_probe = GetUpscalerAvailability().xess_probe_enabled;
  if (upscale_modes::HasStartupPath(chosen, xess_probe)) {
    // Whether this PC can run it is known once the probe of its backend ends. The probes are
    // started with the renderer (before the game runs) and take well under a second. DLSS's
    // answer does not wait for Streamline's own start (slInit and NGX: from 2 s to over 10 s on a
    // cold start): an RTX card whose files are in place and signed counts as able to run it as soon
    // as the worker has looked at them (temporal_dlss.cpp PublishEarlyVerdict), and the rest of the
    // start finishes in the background; if it fails, the backend says so plainly and the game
    // goes on without DLSS. So a slow Streamline start never changes the player's mode here. A
    // build without that backend never starts a probe, and nothing is waited for.
    // CHECK: that the game makes its renderer after the renderer has started the probe (in a log,
    // the "[gpu] ffx: ready" line, or for DLSS the "[gpu] dlss: ... counts as able to run" line,
    // comes before "[gpu] upscaler at start:"); if not, the start is decided as not able to run
    // and logged so.
#if defined(LARECOMP_HAS_FFX)
    constexpr bool kHasFfx = true;
#else
    constexpr bool kHasFfx = false;
#endif
#if defined(LARECOMP_HAS_DLSS)
    constexpr bool kHasDlss = true;
#else
    constexpr bool kHasDlss = false;
#endif
    const bool has_backend =
#if defined(__APPLE__)
                             chosen == Upscaler::kMetalFx ? true :
#endif
                             chosen == Upscaler::kXeSS ? xess_probe
                             : chosen == Upscaler::kDlss ? kHasDlss : kHasFfx;
    constexpr auto kProbeWait = std::chrono::seconds(4);  // the game's thread, at its renderer's creation
    const auto give_up = std::chrono::steady_clock::now() + kProbeWait;
    while (has_backend && !GetUpscalerAvailability().ProbeEnded(chosen) &&
           std::chrono::steady_clock::now() < give_up) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const UpscalerAvailability a = GetUpscalerAvailability();
    probed = a.ProbeEnded(chosen);
    runs = probed && a.CanRun(chosen);
  }
  UpscaleMode mode = SavedUpscaleMode(chosen);
#if defined(__APPLE__)
  if (chosen == Upscaler::kMetalFx &&
      upscale_modes::Lower(larecomp::settings::mcla_gpu_metalfx_mode.Get()) == "auto") {
    mode = g_metalfx_startup_sizing_mode.load(std::memory_order_acquire);
  }
#endif
  const StartUpscale start{
      .decided = true, .probed = probed, .upscaler = chosen, .runs = runs, .mode = mode};
  g_start_upscale.store(upscale_modes::PackStartUpscale(start), std::memory_order_release);
  if (chosen != Upscaler::kOff) {
    if (runs) {
      REXLOG_INFO("[gpu] upscaler at start: {} {} ({}% of the output per direction, ratio {:.2f}): the "
                  "3D scene starts at that share of the output (the window's, the screen's scale: "
                  "see the \"render scale\" line; the upscaler and its mode can be changed while "
                  "the game runs, at a frame boundary)",
                  UpscalerName(chosen), ModeInfoOf(chosen, mode).name,
                  ModeInfoOf(chosen, mode).percent, ModeInfoOf(chosen, mode).ratio);
    } else {
      const char* reason = "its probe has not ended (or this build has no upscaler runtime)";
      if (chosen == Upscaler::kXeSS) {
        reason = xess_probe ? "XeSS-SR is not ready" : "this build has no XeSS runtime";
      } else if (probed) {
        reason = "this PC cannot run it";
      } else if (chosen == Upscaler::kDlss) {
        reason = "Streamline did not say within the wait whether this card can run it "
                 "(this is not an RTX card by its name, or its start is very slow)";
      }
      REXLOG_INFO("[gpu] upscaler at start: {} is chosen but {}: the scene is drawn at the render "
                  "scale",
                  UpscalerName(chosen), reason);
    }
  }
}

}  // namespace

StartUpscale GetStartUpscale() {
  static std::once_flag once;
  std::call_once(once, DecideStartUpscale);
  return PeekStartUpscale();
}

StartUpscale PeekStartUpscale() {
  return upscale_modes::UnpackStartUpscale(g_start_upscale.load(std::memory_order_acquire));
}

#if !defined(LARECOMP_HAS_FFX)
// A build without LARECOMP_FFX_SDK_DIR: no backend, nothing listed, nothing loaded.
std::unique_ptr<TemporalBackend> MakeFfxBackend() {
  return nullptr;
}
#endif

#if !defined(LARECOMP_HAS_DLSS)
// A build without the Streamline headers (cmake/FetchStreamline.cmake): no backend, nothing listed,
// nothing loaded.
std::unique_ptr<TemporalBackend> MakeDlssBackend() {
  return nullptr;
}
#endif

}  // namespace mcla::gpu

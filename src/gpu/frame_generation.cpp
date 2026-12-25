// MCLA GPU renderer -- FSR 3.1 frame generation. See frame_generation.h.
//
// The pacing follows the formulas of AMD's FidelityFX frame interpolation swap chain (MIT, FidelityFX
// SDK, framegeneration/include/ffx_framegeneration_api_types.h, "Tuning varianceFactor and
// safetyMarginInMs": the present interval is the average frame time less the variance times a factor
// (0.1) less a margin (0.1 ms)). The design of the pacer thread and the rules around it (the interval
// window, the stalled-pacer timeout, the cap, the context's release) are those of the MCLA fork's
// Vulkan frame generation, written by the same author (patches/rexglue-frame-generation.patch).

#include "frame_generation.h"
#include "mirror_draws.h"
#if defined(LARECOMP_GPU_HAS_METAL)
#include "frame_generation_metal.h"
#endif
#include "performance_card.h"
#include "settings/immortal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <utility>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>  // _mm_pause, for the pacer's last-microseconds spin
#endif

#include "backend.h"
#include "descriptors.h"
#include "device.h"
#include "display_refresh.h"
#include "frame.h"
#include "frame_layers.h"
#include "gpu.h"
#include "host_passes.h"
#include "host_shaders.h"
#include "latency.h"
#include "pass_timing.h"
#include "swap_chain.h"
#include "temporal.h"
#include "texture_bytes.h"
#include "thread_load.h"
#include "vram_budget.h"

#include "os/thread_priority.h"
#include "os/thread_qos.h"


namespace mcla::gpu {

#ifndef _WIN32
namespace backend::vulkan {
bool WaitFrameGenerationFence(plume::RenderCommandFence* fence, uint64_t timeout_ns);
}
#endif

namespace {

using Clock = std::chrono::steady_clock;

#if defined(LARECOMP_GPU_HAS_METAL)
constexpr const char* kFrameGenerationProvider = "MetalFX";
constexpr const char* kNoFrameGeneration = "this build has no MetalFX frame generation";
constexpr const char* kRetryFrameGeneration = "select Off then MetalFX to try again";
#else
constexpr const char* kFrameGenerationProvider = "FSR 3.1";
constexpr const char* kNoFrameGeneration = "this build has no AMD FidelityFX frame generation";
constexpr const char* kRetryFrameGeneration = "select Off then FSR 3.1 to try again";
#endif

// What the pause menu, the frame limiter and the latency reducer read, from any thread.
constexpr uint32_t kBitProbed = 1u << 0;
constexpr uint32_t kBitAvailable = 1u << 1;
constexpr uint32_t kBitFailed = 1u << 2;
constexpr uint32_t kBitRunning = 1u << 3;
constexpr uint32_t kBitNoRoom = 1u << 4;
constexpr uint32_t kBitRecovering = 1u << 5;
std::atomic<uint32_t> g_bits{0};
std::atomic<uint32_t> g_refresh_hz{0};
std::atomic<bool> g_window_hidden{false};
std::atomic<bool> g_reset_recovery{false};
std::mutex g_why_mutex;
std::string& g_why = larecomp::Leak<std::string>();

// HALF DISPLAY: the floor of 97% of half the refresh rate, on a display of 100 Hz or more.
uint32_t HalfDisplayCap(uint32_t hz) {
  return hz >= 100 ? uint32_t(std::floor(0.97 * double(hz) / 2.0)) : 0u;
}

struct PreparePush {  // hlsl/fg_prepare_ps.hlsl
  uint32_t scene;
  uint32_t flags;
  uint32_t src_width;
  uint32_t src_height;
  uint32_t out_width;
  uint32_t out_height;
  uint32_t gap;  // FrameLayers::Frame::gap: the first source columns and rows are read from the next
};
struct ComposePush {  // hlsl/fg_compose_ps.hlsl
  uint32_t generated;
  uint32_t ui;
  uint32_t flags;
  uint32_t src_width;
  uint32_t src_height;
  uint32_t out_width;
  uint32_t out_height;
  uint32_t gap;  // the same, for the UI layer
  float ui_alpha;  // the HUD fade (FrameLayers::UiAlphaFor, ui_fade.h)
  uint32_t current;    // the real frame's scene at the generation size, bindless slot
  uint32_t mirror[4];  // where it is shown instead of the generated one: the HUD mirror, left, top, right, bottom
};
struct CopyPush {  // hlsl/fg_copy_ps.hlsl
  uint32_t source;
};
static_assert(sizeof(PreparePush) <= HostPasses::kPushConstantBytes);
static_assert(sizeof(ComposePush) <= HostPasses::kPushConstantBytes);
constexpr uint32_t kFlagFloatScene = 1u;

constexpr plume::RenderFormat kGenerationFormat = plume::RenderFormat::R16G16B16A16_FLOAT;
constexpr plume::RenderTextureFlags kOutputFlags =
    plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS
#if defined(LARECOMP_GPU_HAS_METAL)
    | plume::RenderTextureFlag::RENDER_TARGET
#endif
    ;

}  // namespace

// ---------------------------------------------------------------------------
// what the rest of the app asks (gpu.h)
// ---------------------------------------------------------------------------

FrameGenerationAvailability GetFrameGenerationAvailability() {
  const uint32_t bits = g_bits.load(std::memory_order_acquire);
  FrameGenerationAvailability a;
  a.probed = (bits & kBitProbed) != 0;
  a.available = (bits & kBitAvailable) != 0;
  a.failed = (bits & kBitFailed) != 0;
  a.no_room = (bits & kBitNoRoom) != 0;
  a.recovering = (bits & kBitRecovering) != 0;
  a.running = (bits & kBitRunning) != 0;
  a.refresh_hz = g_refresh_hz.load(std::memory_order_relaxed);
  a.half_display = HalfDisplayCap(a.refresh_hz);
  {
    std::lock_guard lock(g_why_mutex);
    a.why = g_why;
  }
  return a;
}

bool FrameGenerationRunning() {
  return (g_bits.load(std::memory_order_acquire) & kBitRunning) != 0;
}

int32_t FrameGenerationFpsLimit(int32_t player_limit) {
  if (!FrameGenerationRunning()) {
    return player_limit;
  }
  const int32_t cap = larecomp::settings::mcla_gpu_frame_generation_fps_limit.Get();
  if (cap >= 0) {
    return cap;
  }
  // HALF DISPLAY: where the display is under 100 Hz, or unknown, the player's own cap applies (half of
  // a 60 or 75 Hz display would be under 50 rendered frames, which looks choppy between the generated
  // ones).
  const uint32_t half = HalfDisplayCap(g_refresh_hz.load(std::memory_order_relaxed));
  return half != 0 ? int32_t(half) : player_limit;
}

// ---------------------------------------------------------------------------
// life
// ---------------------------------------------------------------------------

FrameGeneration::FrameGeneration() = default;

FrameGeneration::~FrameGeneration() {
  if (!StopPacer() && !pacer_timed_out_.exchange(true))
    REXLOG_ERROR("[gpu] frame generation: the pacer still owns resources at destruction");
}

void SetFrameGenerationWindowHidden(bool hidden) { g_window_hidden.store(hidden); }
bool FrameGenerationWindowHidden() { return g_window_hidden.load(); }
void ResetFrameGenerationRecovery() { g_reset_recovery.store(true); }

void FrameGeneration::UpdateRecovery(bool selected) {
  const bool hidden = FrameGenerationWindowHidden(), timed_out = pacer_timed_out_.load();
  if (g_reset_recovery.exchange(false)) recovery_.Update(false, hidden, active_, timed_out);
  if (recovery_.Update(selected, hidden, active_, timed_out))
    REXLOG_WARN("[gpu] frame generation: three timeouts; {}", kRetryFrameGeneration);
}

void FrameGeneration::NoteRealPresent(bool ok) {
  if (!active_ && recovery_.retrying)
    recovery_.RealPresent(ok && !FrameGenerationWindowHidden(), NowUs());
}

int64_t FrameGeneration::NowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch())
      .count();
}

void FrameGeneration::Initialize(Device& device, FrameRing& frames, HostPasses& passes,
                                 PassTiming& pass_timing, FrameLayers& layers,
                                 TemporalSystem& temporal, SwapChain& swap_chain) {
  device_ = &device;
  frames_ = &frames;
  passes_ = &passes;
  pass_timing_ = &pass_timing;
  layers_ = &layers;
  temporal_ = &temporal;
  swap_chain_ = &swap_chain;
  initialized_ = true;
#if defined(LARECOMP_GPU_HAS_METAL)
  backend_ = MakeMetalFrameGeneration();
#elif defined(LARECOMP_HAS_FFX_FG)
  backend_ = MakeFfxFrameGeneration();
#endif
  if (backend_) {
    backend_->Probe(device, frames);
  } else {
    {
      std::lock_guard lock(g_why_mutex);
      g_why = kNoFrameGeneration;
    }
    g_bits.store(kBitProbed, std::memory_order_release);
    REXLOG_INFO("[gpu] frame generation: not offered, {}", kNoFrameGeneration);
  }
  UpdateDisplayRefresh();
}

bool FrameGeneration::StopPacer(std::chrono::milliseconds limit) {
  std::thread thread;
  {
    std::unique_lock lock(mu_);
    if (!thread_.joinable()) {
      return true;
    }
    stop_ = true;
    cv_.notify_all();
    if (!cv_.wait_for(lock, limit, [this] { return !running_; })) {
      PacerTimedOut("stop");
      return false;
    }
    thread = std::move(thread_);
  }
  thread.join();
  return true;
}

bool FrameGeneration::PacerStopPending() {
  std::lock_guard lock(mu_);
  return ffx_fg::PacerStopPending(pacer_timed_out_.load(), stop_, running_);
}

void FrameGeneration::AbandonPacer() {
  std::lock_guard lock(mu_);
  abandon_pacer_.store(true);
  stop_ = true;
  cv_.notify_all();
}

bool FrameGeneration::WaitForAbandonedPacer(std::chrono::milliseconds limit) {
  std::unique_lock lock(mu_);
  return cv_.wait_for(lock, limit, [this] { return !running_; });
}

void FrameGeneration::Shutdown() {
  if (!StopPacer()) return;
  if (backend_) {
    backend_->Shutdown();
    backend_.reset();
  }
  for (HostImage* image : {&color_, &generated_, &composed_}) {
    *image = HostImage{};
  }
  for (Slot& slot : slots_) {
    slot.generated = HostImage{};
    slot.real = HostImage{};
    slot.marker.reset();
    slot.frame_done.reset();
  }
  prepare_pipeline_.reset();
  compose_pipeline_.reset();
  copy_pipeline_.reset();
  prepare_shader_.reset();
  compose_shader_.reset();
  copy_shader_.reset();
  g_bits.store(0, std::memory_order_release);
  ClearMemoryBlock();
  have_request_ = false;
  initialized_ = false;
}

void FrameGeneration::ReleaseQueue() {
  for (Lane& lane : lanes_) {
    lane = Lane{};
  }
  idle_list_.reset();
  idle_fence_.reset();
  present_queue_.reset();
}

// ---------------------------------------------------------------------------
// the setting
// ---------------------------------------------------------------------------

bool FrameGeneration::WantedBySetting() const {
#if defined(LARECOMP_GPU_HAS_METAL)
  return larecomp::settings::mcla_gpu_frame_generation.Get() == "metalfx";
#else
  return larecomp::settings::mcla_gpu_frame_generation.Get() == "fsr31";
#endif
}

bool FrameGeneration::WantsVsync() const {
  return !larecomp::settings::mcla_gpu_frame_generation_tearing.Get();
}

void FrameGeneration::UpdateDisplayRefresh() {
  const auto now = Clock::now();
  if (refresh_read_ != Clock::time_point{} && now - refresh_read_ < std::chrono::seconds(2)) {
    return;
  }
  refresh_read_ = now;
  if (!swap_chain_) {
    return;
  }
  const uint32_t hz = FrameGenerationRefresh(
#if defined(LARECOMP_GPU_HAS_METAL)
      ActiveBackend() == Backend::kMetal,
#else
      false,
#endif
      [&] { return ReadDisplayRefreshHz(swap_chain_->window()); },
      [&] { return swap_chain_->native() ? swap_chain_->native()->getRefreshRate() : 0u; });
  if (hz != refresh_hz_) {
    refresh_hz_ = hz;
    g_refresh_hz.store(hz, std::memory_order_relaxed);
    REXLOG_INFO("[gpu] frame generation: the display the window is on runs at {} Hz{}", hz,
                HalfDisplayCap(hz) != 0
                    ? std::format("; HALF DISPLAY is {} rendered frames a second", HalfDisplayCap(hz))
                    : std::string("; HALF DISPLAY is not offered under 100 Hz (or when it is "
                                  "unknown), fps_limit applies"));
  }
}

void FrameGeneration::Publish(bool setting) {
  uint32_t bits = 0;
  std::string why;
  if (!backend_) {
    bits = kBitProbed;
    why = kNoFrameGeneration;
  } else {
    const FgBackendStatus st = backend_->Status();
    const bool probed = st.state == FgBackendState::kAvailable || st.state == FgBackendState::kUnavailable;
    const bool failed = st.failed || failed_ || recovery_.Latched();
    if (probed) bits |= kBitProbed;
    if (st.state == FgBackendState::kAvailable && !failed) bits |= kBitAvailable;
    if (failed) bits |= kBitFailed;
    if (st.state == FgBackendState::kUnavailable || failed) {
      why = st.reason.empty() ? std::string("frame generation could not be switched on") : st.reason;
    }
  }
  if (active_ && !PresentationBlocked()) bits |= kBitRunning;
  if (recovery_.retrying) {
    if (!recovery_.Latched()) bits |= kBitRecovering;
    why = recovery_.Latched() ? kRetryFrameGeneration
                              : "waiting for five seconds of normal real-frame presentation";
  }
  if (memory_blocked_) {
    bits |= kBitNoRoom;
    if (why.empty()) {
      why = memory_reason_;
    }
  }
  (void)setting;
  const uint32_t before = g_bits.exchange(bits, std::memory_order_acq_rel);
  if (!why.empty() || before != bits) {
    std::lock_guard lock(g_why_mutex);
    g_why = why;
  }
}

FrameGeneration::Change FrameGeneration::Poll(bool can_switch_on) {
  if (!initialized_) {
    return Change::kNone;
  }
  UpdateDisplayRefresh();
  const bool setting = WantedBySetting();
  UpdateRecovery(setting);
  if (!setting && backend_) backend_->ResetFailure();
  FgBackendStatus st;
  if (backend_) {
    st = backend_->Status();
  }
  const bool can_run = backend_ && st.state == FgBackendState::kAvailable && !st.failed && !failed_;
  bool wanted = setting && can_run &&
      recovery_.CanGenerate(FrameGenerationWindowHidden(), pacer_timed_out_.load());
  if (!wanted) {
    ClearMemoryBlock();  // a setting that is off, or cannot run, has nothing to wait for
  } else {
    if (st.no_memory && !memory_blocked_) {
      BlockForMemory(st.reason);  // the runtime ran out of video memory making the context
    }
    if (active_) {
      wanted = !memory_blocked_;  // set by Generate, AcquireSlot or the line above: switched off
    } else if (!switching_on_) {
      wanted = can_switch_on && RoomToSwitchOn();
    }
  }
  wanted_ = wanted;
  Publish(setting);
  if (setting && !can_run && !logged_unavailable_ &&
      (!backend_ || st.state == FgBackendState::kUnavailable || st.failed || failed_)) {
    logged_unavailable_ = true;
    REXLOG_INFO("[gpu] frame generation is chosen but cannot run here: {}",
                !backend_ ? kNoFrameGeneration
                          : (st.reason.empty() ? "it failed earlier in this session" : st.reason));
  }
  // The groundwork follows the setting while it can run: the temporal system keeps the depth and the
  // vectors, the frame layers keep the hudless colour and the UI layer.
  const bool need = wanted_ || active_;
  temporal_->RequestVectors(need);
  layers_->Request(FrameLayers::kRequesterFrameGeneration, need);
  if (wanted_ && !active_) {
    return Change::kOn;
  }
  if (active_ && !wanted_) {
    if (PacerStopPending()) return Change::kNone;
    return Change::kOff;
  }
  return Change::kNone;
}

bool FrameGeneration::MakeGenerationPasses() {
  if (prepare_pipeline_ && compose_pipeline_) {
    return true;
  }
  const HostShaderBlob prepare = FrameGenerationPreparePixelShader();
  const HostShaderBlob compose = FrameGenerationComposePixelShader();
  prepare_shader_ = passes_->CreateShader(prepare.data, prepare.size, prepare.name);
  compose_shader_ = passes_->CreateShader(compose.data, compose.size, compose.name);
  if (!prepare_shader_ || !compose_shader_) {
    return false;
  }
  prepare_pipeline_ =
      passes_->CreatePipeline(*prepare_shader_, kGenerationFormat, "frame generation prepare");
  compose_pipeline_ =
      passes_->CreatePipeline(*compose_shader_, kGenerationFormat, "frame generation compose");
  return prepare_pipeline_ && compose_pipeline_;
}

// ---------------------------------------------------------------------------
// video memory (frame_generation.h "Memory")
// ---------------------------------------------------------------------------

void FrameGeneration::GenerationSize(uint32_t src_w, uint32_t src_h, uint32_t window_w,
                                     uint32_t window_h, uint32_t* gen_w, uint32_t* gen_h) {
  *gen_w = src_w;
  *gen_h = src_h;
  if (window_w != 0 && window_h != 0 && src_w != 0 && src_h != 0) {
    const double scale = std::min(double(window_w) / double(src_w), double(window_h) / double(src_h));
    if (scale < 1.0) {
      *gen_w = std::max<uint32_t>(uint32_t(std::lround(double(src_w) * scale)), 1u);
      *gen_h = std::max<uint32_t>(uint32_t(std::lround(double(src_h) * scale)), 1u);
    }
  }
}

std::string FrameGeneration::MemoryProblem(const FgContextRequest& request, uint64_t other_bytes,
                                           std::string* figures) const {
  if (!device_ || !backend_) {
    return {};
  }
  // The three generation images, what the caller adds (the present images and the groundwork when
  // switching on) and AMD's context as the last context the runtime reported on suggests.
  const uint64_t images =
      3 * TextureBytes(request.generation_size[0], request.generation_size[1], 1, kGenerationFormat) +
      other_bytes;
  const uint64_t context = backend_->EstimateContextBytes(request);
  const uint64_t need = images + context;
  const backend::VideoMemory memory = device_->QueryVideoMemory();
  const std::string account = std::format(
#if defined(LARECOMP_GPU_HAS_METAL)
      "it needs at least {} MiB ({} MiB of images, {} MiB of MetalFX history for {}x{}; "
      "the interpolator's own allocation is not reported) and {}",
#else
      "it needs about {} MiB ({} MiB of images, about {} MiB for AMD's context for {}x{}) and {}",
#endif
      need >> 20, images >> 20, context >> 20, request.generation_size[0], request.generation_size[1],
      memory.budget != 0 ? std::format("{} of {} MiB are in use", memory.used >> 20, memory.budget >> 20)
                         : std::string("the card reports no budget"));
  if (figures) {
    *figures = account;
  }
  if (VideoMemoryBudget::HasRoomFor(memory, need)) {
    return {};
  }
  return "not enough free video memory: " + account;
}

std::string FrameGeneration::SwitchOnProblem(std::string* figures) const {
  if (!swap_chain_ || !device_ || !layers_ || !temporal_) {
    return {};
  }
  const uint32_t window_w = swap_chain_->width();
  const uint32_t window_h = swap_chain_->height();
  if (window_w == 0 || window_h == 0) {
    return {};
  }
  // The picture the last generation saw (forgotten when it went off), else one that fills the
  // window: the generated frame is never larger than the window, so this is the most it can need.
  const uint32_t src_w = last_source_[0] != 0 ? last_source_[0] : window_w;
  const uint32_t src_h = last_source_[1] != 0 ? last_source_[1] : window_h;
  FgContextRequest request;
  GenerationSize(src_w, src_h, window_w, window_h, &request.generation_size[0],
                 &request.generation_size[1]);
  request.render_size[0] = request.generation_size[0];
  request.render_size[1] = request.generation_size[1];
  // What switching on makes besides the generation images and the context: the present images (two
  // slots of a pair, at the window's size in the swap chain's format) and the groundwork it asks
  // the others for, unless they have it already: the frame layers' two 8-bit images at the
  // picture's size, and the temporal system's kept depth (two, R32_FLOAT) and vectors (RG16F), at
  // most the generated frame's size.
  uint64_t other = uint64_t(kSlots) * 2 *
                   TextureBytes(window_w, window_h, 1, swap_chain_->format());
  if (!layers_->active()) {
    other += 2 * TextureBytes(src_w, src_h, 1, plume::RenderFormat::R8G8B8A8_UNORM);
  }
  if (temporal_->motion().HeldBytes() == 0) {
    other += uint64_t(2 * 4 + 4) * request.generation_size[0] * request.generation_size[1];
  }
  return MemoryProblem(request, other, figures);
}

bool FrameGeneration::RoomToSwitchOn() {
  const Clock::time_point now = Clock::now();
  if (memory_blocked_ && now < memory_retry_) {
    return false;
  }
  std::string figures;
  const std::string problem = SwitchOnProblem(&figures);
  if (!problem.empty()) {
    REXLOG_WARN("[gpu] frame generation: {}; requesting the selected mode", problem);
  }
  if (memory_blocked_ && backend_) {
    backend_->Release();  // forgets an answer that the runtime ran out of memory
  }
  REXLOG_INFO("[gpu] frame generation: {}{}", figures,
              memory_blocked_ ? "; retrying after an allocation failure" : "");
  ClearMemoryBlock();
  return true;
}

void FrameGeneration::BlockForMemory(const std::string& problem) {
  const Clock::time_point now = Clock::now();
  if (memory_blocked_ && now < memory_retry_) {
    return;  // already waiting: a second sign in the same stretch does not move the wait
  }
  memory_blocked_ = true;
  memory_reason_ = problem;
  memory_retry_ = now + memory_delay_;
  if (!memory_logged_) {
    memory_logged_ = true;
    REXLOG_INFO("[gpu] frame generation: {}; it is {} and looked at again after {} s, then less "
                "often (up to {} s); nothing else is released to make room for it",
                problem, active_ ? "switched off" : "not switched on", memory_delay_.count(),
                kMemoryRetryMax.count());
  }
  memory_delay_ = std::min(memory_delay_ * 2, kMemoryRetryMax);
}

bool FrameGeneration::ImagesFailed(const char* what, uint64_t bytes) {
  const backend::VideoMemory memory = device_->QueryVideoMemory();
  if (memory.budget != 0 && VideoMemoryBudget::HasRoomFor(memory, bytes)) {
    return false;  // the card has room: not a matter of waiting for it
  }
  BlockForMemory(std::format("not enough free video memory: its {} images could not be made ({} of "
                             "{} MiB are in use)",
                             what, memory.used >> 20, memory.budget >> 20));
  return true;
}

void FrameGeneration::ClearMemoryBlock() {
  memory_blocked_ = false;
  memory_logged_ = false;
  memory_reason_.clear();
  memory_retry_ = Clock::time_point{};
  memory_delay_ = kMemoryRetryFirst;
}

bool FrameGeneration::MakeQueue(plume::RenderFormat format) {
  plume::RenderDevice* dev = device_->device();
  if (!present_queue_) {
    present_queue_ = dev->createCommandQueue(plume::RenderCommandListType::DIRECT);
    if (!present_queue_ || backend::IsNullBacked(present_queue_.get())) {
      present_queue_.reset();
      REXLOG_ERROR("[gpu] frame generation: a second queue for the presents could not be made");
      return false;
    }
    if (larecomp::settings::mcla_gpu_frame_generation_shared_queue.Get()) {
      backend::ShareNativeQueue(device_->queue(), present_queue_.get());
    }
    shared_queue_ = backend::SharesNativeQueue(device_->queue(), present_queue_.get());
    early_copy_ = shared_queue_ && larecomp::settings::mcla_gpu_frame_generation_early_copy.Get();
    bool ok = true;
    for (Lane& lane : lanes_) {
      lane.acquire = dev->createCommandSemaphore();
      lane.list = present_queue_->createCommandList();
      lane.fence = dev->createCommandFence();
      ok = ok && lane.acquire && lane.list && lane.fence;
    }
    idle_list_ = present_queue_->createCommandList();
    idle_fence_ = dev->createCommandFence();
    ok = ok && idle_list_ && idle_fence_;
    for (Slot& slot : slots_) {
      if (!slot.marker) {
        slot.marker = device_->queue()->createCommandList();
        slot.frame_done = dev->createCommandFence();
      }
      ok = ok && slot.marker && slot.frame_done;
    }
    if (!ok) {
      ReleaseQueue();
      REXLOG_ERROR("[gpu] frame generation: the present queue's lists and fences could not be made");
      return false;
    }
  }
  if (!copy_shader_) {
    const HostShaderBlob copy = FrameGenerationCopyPixelShader();
    copy_shader_ = passes_->CreateShader(copy.data, copy.size, copy.name);
  }
  if (!copy_shader_) {
    return false;
  }
  if (!copy_pipeline_ || copy_format_ != format) {
    copy_pipeline_ = passes_->CreatePipeline(*copy_shader_, format, "frame generation copy");
    copy_format_ = format;
  }
  return copy_pipeline_ != nullptr;
}

bool FrameGeneration::PrepareSwitchOn(plume::RenderFormat format) {
  if (!MakeGenerationPasses() || !MakeQueue(format)) {
    failed_ = true;
    REXLOG_ERROR("[gpu] frame generation: it could not be set up (a pipeline or the present queue "
                 "could not be made, reason above); it stays off for this session");
    return false;
  }
  switching_on_ = true;
  return true;
}

void FrameGeneration::OnSwapChainChanged() {
  if (!present_queue_ || !swap_chain_) {
    return;
  }
  if (!MakeQueue(swap_chain_->format())) {
    failed_ = true;
    REXLOG_ERROR("[gpu] frame generation: the copy pass for the new swap chain could not be made");
  }
}

void FrameGeneration::CompleteSwitch(Change change, bool ok) {
  if (change == Change::kOn) {
    switching_on_ = false;
    if (!ok) {
      failed_ = true;
      ReleaseQueue();
      REXLOG_ERROR("[gpu] frame generation: the swap chain could not be made on the present queue; "
                   "it stays off for this session");
      Publish(true);
      return;
    }
    // The swap chain was just replaced; read the new chain before reporting its rate.
    refresh_read_ = {};
    UpdateDisplayRefresh();
    active_ = true;
    recovery_.retrying = false;
    {
      std::lock_guard lock(mu_);
      stop_ = false;
      pause_ = false;
      idle_ = false;
      busy_ = false;
      queue_.clear();
      copies_pending_ = false;
      for (bool& free : slot_free_) free = true;
      running_ = true;
    }
    stalled_ = false;
    pending_slot_wait_us_ = 0;
    summary_begin_ = Clock::now();
    slot_cursor_ = 0;
    interval_count_ = 0;
    interval_next_ = 0;
    last_present_us_ = 0;
    last_handed_us_ = 0;
    last_generated_frame_ = ~uint64_t(0);
    idle_guest_frames_ = 0;
    thread_ = std::thread([this] { PacerMain(); });
    Publish(true);
    REXLOG_INFO("[gpu] frame generation: on ({}; the swap chain is on the present queue, {}, "
                "{}, the frame limit counts rendered frames: {})",
                kFrameGenerationProvider,
                larecomp::settings::mcla_gpu_frame_generation_tearing.Get() ? "presents are immediate (they may tear)"
                                                                : "presents are FIFO",
                refresh_hz_ ? std::format("the display runs at {} Hz", refresh_hz_)
                            : std::string("the display refresh is unknown"),
                larecomp::settings::mcla_gpu_frame_generation_fps_limit.Get() < 0
                    ? std::format("HALF DISPLAY, {}", HalfDisplayCap(refresh_hz_) != 0
                                                          ? std::to_string(HalfDisplayCap(refresh_hz_))
                                                          : std::string("not offered here, fps_limit"))
                    : std::to_string(larecomp::settings::mcla_gpu_frame_generation_fps_limit.Get()));
    REXLOG_INFO("[gpu] frame generation: the present queue {}",
                !shared_queue_ ? "is its own; each picture is copied once its frame is done"
                : early_copy_  ? "is shared with the render queue; both pictures of a pair are copied "
                                 "as it is handed over, ahead of the next frame"
                               : "is shared with the render queue; each picture is copied once its "
                                 "frame is done (mcla_gpu_frame_generation_early_copy is off)");
    return;
  }
  // Off: the swap chain is back on the render queue (or could not be made at all).
  if (!StopPacer()) return;
#if defined(LARECOMP_GPU_HAS_METAL)
  if (active_) REXLOG_INFO("[gpu] {}", TakeSummary());
#endif
  UpdateRecovery(WantedBySetting());
  pacer_timed_out_.store(false);
  active_ = false;
  switching_on_ = false;
  last_source_[0] = last_source_[1] = 0;  // the next switch on is estimated from the window
  ReleaseQueue();
  ReleaseResources("frame generation is off");
  for (Slot& slot : slots_) {
    passes_->ReleaseImage(slot.generated);
    passes_->ReleaseImage(slot.real);
  }
  Publish(false);
  REXLOG_INFO("[gpu] frame generation: off{}; the swap chain is back on the render queue",
              ok ? "" : " (the switch had trouble: see above)");
}

void FrameGeneration::ReleaseResources(const char* why) {
  if (backend_) {
    backend_->Release();
  }
  const bool had = color_.texture || generated_.texture || composed_.texture;
  passes_->ReleaseImage(color_);
  passes_->ReleaseImage(generated_);
  passes_->ReleaseImage(composed_);
  have_request_ = false;  // the next context is asked for with a look at the budget again
  last_generated_frame_ = ~uint64_t(0);
  idle_guest_frames_ = 0;
  if (had && !released_) {
    REXLOG_INFO("[gpu] frame generation: the context and the generation images are released ({})",
                why);
  }
  released_ = true;
}

void FrameGeneration::NoteNotGenerated() {
  if (++idle_guest_frames_ >= kReleaseAfterFrames && !released_) {
    ReleaseResources(std::format("nothing to generate from for {} guest frames", kReleaseAfterFrames)
                         .c_str());
  }
}

// ---------------------------------------------------------------------------
// the frame
// ---------------------------------------------------------------------------

void FrameGeneration::ReturnSlot(const Pair& pair) {
  std::lock_guard lock(mu_);
  slot_free_[pair.index] = true;
  cv_.notify_all();
}

bool FrameGeneration::Submit(const Pair& pair, bool has_generated, uint64_t latency_frame,
                             bool guest_frame) {
  if (!device_ || device_->IsLost()) {
    ReturnSlot(pair);
    return false;
  }
  Slot& slot = slots_[pair.index];
  // Behind the frame's list, on the render queue: its fence is complete when the frame's work is.
  slot.marker->begin();
  slot.marker->end();
  const plume::RenderCommandList* lists[] = {slot.marker.get()};
  device_->queue()->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, slot.frame_done.get());
  if (device_->CheckLost("frame generation pair submit")) {
    ReturnSlot(pair);
    return false;
  }
  {
    std::lock_guard lock(mu_);
    Item item;
#if defined(LARECOMP_GPU_HAS_METAL)
    item.metal_log = pair.metal_log;
#endif
    item.slot = pair.index;
    item.has_generated = has_generated;
    item.latency_frame = latency_frame;
    item.guest_frame = guest_frame;
    item.chain = swap_chain_->display_revision();
    item.early_copy = early_copy_ && second_image_.Wanted(item.chain);
    copies_pending_ = item.early_copy;
    item.handed_us = NowUs();
    if (guest_frame) {
      item.slot_wait_us = pending_slot_wait_us_;
      pending_slot_wait_us_ = 0;
    }
    if (busy_ || !queue_.empty()) {
      ++stats_.handed_while_busy;
    }
    queue_.push_back(item);
    cv_.notify_all();
  }
  slot_cursor_ = (slot_cursor_ + 1) % kSlots;
  return true;
}

void FrameGeneration::WaitForCopies() {
  std::unique_lock lock(mu_);
  if (!copies_pending_) {
    return;
  }
  // Not left out of the rendered interval as a slot wait is: the GPU still has the frame before to
  // draw, so this holds back the submission and not the pace.
  const auto begin = Clock::now();
  ++stats_.copy_waits;
  const ScopedGpuWait gpu_wait;
  cv_.wait_for(lock, kStallTimeout, [&] {
    return !copies_pending_ || stop_ || !running_ || device_->IsLost() || PresentationBlocked();
  });
  stats_.copy_wait_ms += std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
}

FrameGeneration::Generated FrameGeneration::Generate(plume::RenderCommandList* list,
                                                     const GenerateArgs& args) {
  Generated none;
  if (!args.guest_frame || !backend_) {
    return none;  // an idle present repeats the last frame: nothing to generate, nothing counted
  }
  ++stats_.guest_frames;
  const auto skip = [&](uint64_t& counter) {
    ++counter;
    NoteNotGenerated();
    return none;
  };
  // No room for it: nothing is made, and the next frame boundary switches it off (Poll).
  if (memory_blocked_) {
    return skip(stats_.not_generated_memory);
  }
  // The HDR debug views and the test pattern show something else than the frame.
  if (larecomp::settings::mcla_gpu_hdr_layers_view.Get() != 0 || larecomp::settings::mcla_gpu_hdr_test_pattern.Get()) {
    return skip(stats_.not_generated_frame);
  }
  const TemporalSystem::FrameState& fr = temporal_->frame();
#if defined(LARECOMP_GPU_HAS_METAL)
  if (!MetalFrameGenerationHistory::CanGenerate(fr.view == temporal::View::kPlay)) {
    return skip(stats_.not_generated_frame);
  }
#endif
  const TemporalMotion::Kept kept = temporal_->motion().kept();
  if (!fr.anchor_ok || !kept.valid || kept.frame != fr.frame || !kept.depth || !kept.motion ||
      !kept.depth->texture || !kept.motion->texture) {
    return skip(stats_.not_generated_frame);
  }
  const FrameLayers::Frame layer = layers_->presentable();
  const uint32_t src_w = args.front_width;
  const uint32_t src_h = args.front_height;
  if (!layer.valid || !layer.IsPictureOf(args.front) || src_w == 0 || src_h == 0 ||
      layer.width < src_w || layer.height < src_h || !layer.hudless || !layer.ui) {
    return skip(stats_.not_generated_frame);
  }
  const HostImage* float_scene = layers_->FloatSceneOf(layer, src_w, src_h);
  const HostImage* scene = float_scene ? float_scene : layer.hudless;
  if (!scene->texture || scene->slot == kInvalidBindlessSlot || !layer.ui->texture ||
      layer.ui->slot == kInvalidBindlessSlot) {
    return skip(stats_.not_generated_frame);
  }

  // The size the generation works at: the picture's, or where the window shows it smaller exactly the
  // size it is shown at (the fork's finding: 1.7 to 2.5 ms at 4K against 0.85 to 1.6 at 1440p).
  uint32_t gen_w = src_w;
  uint32_t gen_h = src_h;
  GenerationSize(src_w, src_h, args.window_width, args.window_height, &gen_w, &gen_h);
  last_source_[0] = src_w;
  last_source_[1] = src_h;
  FgContextRequest request;
  request.render_size[0] = kept.depth->width;
  request.render_size[1] = kept.depth->height;
  request.generation_size[0] = gen_w;
  request.generation_size[1] = gen_h;
  if (!have_request_ || !(requested_ == request)) {
    // The old context may still be live while the worker makes this size.
    std::string figures;
    const std::string problem = MemoryProblem(request, 0, &figures);
    if (!problem.empty()) {
      REXLOG_WARN("[gpu] frame generation: {}; requesting the selected context", problem);
    }
    REXLOG_INFO("[gpu] frame generation: {}: asking for a context for the generated frame at "
                "{}x{} (render {}x{})",
                figures, gen_w, gen_h, request.render_size[0], request.render_size[1]);
    requested_ = request;
    have_request_ = true;
  }
  backend_->Request(request);
  if (!backend_->Ready(request)) {
    last_generated_frame_ = ~uint64_t(0);  // the first generation of a context starts afresh
    return skip(stats_.not_generated_context);
  }
  if (!EnsureGenerationImages(gen_w, gen_h, args.output_width, args.output_height,
                              kGenerationFormat, kOutputFlags)) {
    if (ImagesFailed("generation", 3 * TextureBytes(gen_w, gen_h, 1, kGenerationFormat))) {
      return skip(stats_.not_generated_memory);
    }
    return skip(stats_.not_generated_frame);
  }
  released_ = false;

  const bool reset = fr.reset != 0 || last_generated_frame_ == ~uint64_t(0) ||
                     last_generated_frame_ + 1 != fr.frame;

  // 1. The scene at the generation size, in the codes the interpolation reads.
  pass_timing_->Mark(list, "frame generation");
  {
    PreparePush push{};
    push.scene = scene->slot;
    push.flags = float_scene ? kFlagFloatScene : 0u;
    push.src_width = src_w;
    push.src_height = src_h;
    push.out_width = gen_w;
    push.out_height = gen_h;
    push.gap = layer.gap;
    passes_->DrawInto(list, color_, prepare_pipeline_.get(), &push, sizeof(push));
  }

  // 2. The interpolation. Outside a render pass: the inputs go to the compute stage's read state
  // (D3D12 NON_PIXEL_SHADER_RESOURCE, Vulkan SHADER_READ_ONLY_OPTIMAL), the output to general; the
  // runtime takes them back to those states; they then go back to what the passes read them in.
  namespace Stage = plume::RenderBarrierStage;
  FgInputs in;
  in.frame_id = ++frame_id_;
  in.reset = reset;
  in.render_size[0] = kept.depth->width;
  in.render_size[1] = kept.depth->height;
  in.generation_size[0] = gen_w;
  in.generation_size[1] = gen_h;
  in.color = {color_.texture.get(), gen_w, gen_h, kGenerationFormat, color_.flags};
  // The vehicles beside uncovered ground are nearer in this one (temporal_mv.h).
  const HostImage* depth = kept.fg_depth && kept.fg_depth->texture ? kept.fg_depth : kept.depth;
  in.depth = {depth->texture.get(), depth->width, depth->height, depth->format, depth->flags};
  in.motion = {kept.motion->texture.get(), kept.motion->width, kept.motion->height,
               kept.motion->format, kept.motion->flags};
  in.output = {generated_.texture.get(), gen_w, gen_h, kGenerationFormat, kOutputFlags};
  in.jitter[0] = fr.jitter[0];
  in.jitter[1] = fr.jitter[1];
  in.frame_time_ms = fr.frame_time_ms;
  in.camera_near = float(fr.camera.near_plane);
  in.camera_far = float(fr.camera.far_plane);
  in.camera_fov_y = float(fr.camera.fov_y);
  for (int i = 0; i < 3; ++i) {
    in.camera_position[i] = float(fr.camera.position[i]);
    in.camera_up[i] = float(fr.camera.up[i]);
    in.camera_right[i] = float(fr.camera.right[i]);
    in.camera_forward[i] = float(fr.camera.forward[i]);
  }
  plume::RenderTextureBarrier to_read[3] = {
      plume::RenderTextureBarrier(color_.texture.get(), plume::RenderTextureLayout::SHADER_READ),
      plume::RenderTextureBarrier(depth->texture.get(), plume::RenderTextureLayout::SHADER_READ),
      plume::RenderTextureBarrier(kept.motion->texture.get(),
                                  plume::RenderTextureLayout::SHADER_READ)};
  list->barriers(Stage::COMPUTE, to_read, 3);
  list->barriers(Stage::COMPUTE, plume::RenderTextureBarrier(generated_.texture.get(),
                                                              plume::RenderTextureLayout::GENERAL));
  const bool ok = backend_->Generate(list, in);
  backend::InvalidateAfterExternalWork(list);
  list->barriers(Stage::GRAPHICS_AND_COMPUTE,
                 plume::RenderTextureBarrier(color_.texture.get(),
                                             plume::RenderTextureLayout::SHADER_READ));
  plume::RenderTextureBarrier back[2] = {
      plume::RenderTextureBarrier(depth->texture.get(), plume::RenderTextureLayout::SHADER_READ),
      plume::RenderTextureBarrier(kept.motion->texture.get(),
                                  plume::RenderTextureLayout::SHADER_READ)};
  list->barriers(Stage::GRAPHICS, back, 2);
  list->barriers(Stage::GRAPHICS_AND_COMPUTE,
                 plume::RenderTextureBarrier(generated_.texture.get(),
                                             plume::RenderTextureLayout::SHADER_READ));
  generated_.layout = plume::RenderTextureLayout::SHADER_READ;
  if (!ok) {
    // The backend logged it and is off for the session: Poll switches frame generation off.
    last_generated_frame_ = ~uint64_t(0);
    return skip(stats_.not_generated_frame);
  }
  last_generated_frame_ = fr.frame;
#if defined(LARECOMP_GPU_HAS_METAL)
  if (metal_history_.SuppressPresent(reset)) {
#else
  if (reset) {
#endif
    // The history starts again with this frame (it was fed to the interpolation): a generated frame
    // between two unrelated pictures is not shown.
    return skip(stats_.not_generated_reset);
  }

  // 3. The generated scene with this frame's UI over it, as the real frame composes it.
  {
    ComposePush push{};
    push.generated = generated_.slot;
    push.ui = layer.ui->slot;
    push.flags = float_scene ? kFlagFloatScene : 0u;
    push.src_width = src_w;
    push.src_height = src_h;
    push.out_width = gen_w;
    push.out_height = gen_h;
    push.gap = layer.gap;
    push.ui_alpha = layers_->UiAlphaFor(layer);
    // The HUD mirror is not interpolated: the trees moving around it tear it, whatever its own vectors say.
    push.current = color_.slot;
    mirror_draws::ScaleRectOut(temporal_->hud_mirror(), kept.depth->width, kept.depth->height, gen_w, gen_h,
                               push.mirror);
    passes_->DrawInto(list, composed_, compose_pipeline_.get(), &push, sizeof(push));
  }
  ++stats_.generated;
  idle_guest_frames_ = 0;
  Generated result;
  result.image = &composed_;
  result.float_scene = float_scene != nullptr;
  return result;
}

uint64_t FrameGeneration::HeldBytes() const {
  uint64_t bytes = 0;
  const auto add = [&bytes](const HostImage& image) {
    if (image.texture) {
      bytes += TextureBytes(image.width, image.height, 1, image.format);
    }
  };
  add(color_);
  add(generated_);
  add(composed_);
  for (const Slot& slot : slots_) {
    add(slot.generated);
    add(slot.real);
  }
  if (backend_) {
    bytes += backend_->Status().context_bytes;
  }
  return bytes;
}

std::string FrameGeneration::TakeSummary() {
  PacerStats pacer;
  {
    std::lock_guard lock(mu_);
    pacer = pacer_stats_;
    pacer_stats_ = PacerStats{};
  }
  const Stats s = stats_;
  stats_ = Stats{};
  const auto now = Clock::now();
  const double window_ms =
      summary_begin_ == Clock::time_point{}
          ? 0.0
          : std::chrono::duration<double, std::milli>(now - summary_begin_).count();
  summary_begin_ = now;
  const double mean_gap = pacer.gaps != 0 ? pacer.gap_sum_ms / double(pacer.gaps) : 0.0;
  const double paced = double(std::max<uint64_t>(pacer.paced_pairs, 1));
  const double images = double(std::max<uint64_t>(pacer.images, 1));
  return std::format(
      "frame generation: {} guest frames, {} generated; not generated: {} no scene or layers, {} "
      "context not ready, {} no room in video memory, {} history starting again; {} dropped (no "
      "free slot), {} slot waits ({:.1f} ms), {} pairs handed over while the pacer was busy | pacer: "
      "{} presents ({} generated), mean gap {:.2f} ms (the {} gaps under half a second; {} longer "
      "ones left out), longest {:.2f} ms, gaps under 3 ms {}, 3-5 {}, 5-7 {}, 7-10 {}, 10-20 {}, "
      "over 20 {}, {} more than 1 ms late, {} failed; paced from a rendered interval of {:.2f} ms "
      "into presents {:.2f} ms apart (over {} pairs) | pacer thread, of {:.0f} ms: {:.0f} ms waiting "
      "for a frame, {:.0f} the frame's fence, {:.0f} timer, {:.0f} Present, {:.0f} acquire, {:.0f} "
      "copy recording, {:.0f} copy fence (per image: Present {:.2f} ms, copy fence {:.2f} ms, "
      "frame fence {:.2f} ms per pair) | shared queue: {} images copied ahead, {} late, {} frames "
      "held for the copies ({:.1f} ms) | {:.0f} MiB",
      s.guest_frames, s.generated, s.not_generated_frame, s.not_generated_context,
      s.not_generated_memory, s.not_generated_reset, s.dropped, s.slot_waits, s.slot_wait_ms,
      s.handed_while_busy, pacer.presents, pacer.generated_presents, mean_gap, pacer.gaps,
      pacer.gap_stalls, pacer.gap_max_ms, pacer.gap_buckets[0], pacer.gap_buckets[1],
      pacer.gap_buckets[2], pacer.gap_buckets[3], pacer.gap_buckets[4], pacer.gap_buckets[5],
      pacer.late, pacer.failed, pacer.interval_sum_ms / paced, pacer.delay_sum_ms / paced,
      pacer.paced_pairs, window_ms, pacer.wait_frame_ms, pacer.frame_fence_ms, pacer.timer_ms,
      pacer.present_ms, pacer.acquire_ms, pacer.copy_record_ms, pacer.copy_fence_ms,
      pacer.present_ms / images, pacer.copy_fence_ms / images,
      pacer.frame_fence_ms / double(std::max<uint64_t>(pacer.items, 1)), pacer.early_images,
      pacer.late_images, s.copy_waits, s.copy_wait_ms,
      double(HeldBytes()) / double(1u << 20));
}

// ---------------------------------------------------------------------------
// the pacer
// ---------------------------------------------------------------------------

bool FrameGeneration::PausePacer() {
  {
    std::unique_lock lock(mu_);
    if (!running_) {
      return true;
    }
    pause_ = true;
    cv_.notify_all();
    const auto parked = [this] { return !running_ || (idle_ && queue_.empty()); };
    // Leave the pause requested after a timeout so the next boundary can observe it parked.
    if (!ffx_fg::WaitForPacerPark(parked(), FrameGenerationWindowHidden(), pacer_timed_out_.load(),
          [&](auto limit) { return cv_.wait_for(lock, limit, parked); },
          [&] { PacerTimedOut("pause", /*even_if_hidden=*/true); })) return false;
  }
#ifdef _WIN32
  if (!DrainPresentQueue()) {
    ResumePacer();
    return false;
  }
#endif
  return true;
}

void FrameGeneration::ResumePacer() {
  std::lock_guard lock(mu_);
  pause_ = false;
  cv_.notify_all();
}

bool FrameGeneration::DrainPresentQueue() {
  // An empty list and a fence of their own behind everything the present queue was given, presents
  // included (as FrameRing::WaitIdle does for the render queue).
  if (abandon_pacer_.load() || !device_ || !present_queue_ || !idle_list_ || !idle_fence_ ||
      device_->CheckLost("frame generation present queue drain")) {
    return false;
  }
  idle_list_->begin();
  idle_list_->end();
  const plume::RenderCommandList* lists[] = {idle_list_.get()};
  present_queue_->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, idle_fence_.get());
  return WaitFence(idle_fence_.get(), ffx_fg::PacerWait::kDrainFence,
                   "frame generation present queue drain submit", "after frame generation drain wait");
}

void FrameGeneration::ReportNextGeneratedPresent() {
  std::lock_guard lock(mu_);
  report_next_generated_present_ = true;
}

void FrameGeneration::PacerTimedOut(const char* wait, bool even_if_hidden) {
  if (ffx_fg::MarkPacerTimeout(!even_if_hidden && FrameGenerationWindowHidden(), pacer_timed_out_)) {
    REXLOG_WARN("[gpu] frame generation: {} timed out; switching to real frames when the queue drains", wait);
    cv_.notify_all();
  }
}

bool FrameGeneration::WaitFence(plume::RenderCommandFence* fence,
                                 [[maybe_unused]] ffx_fg::PacerWait kind,
                                 const char* before, const char* after) {
#ifndef _WIN32
  pending_pacer_fence_ = nullptr;
#endif
  if (abandon_pacer_.load() || !device_ || !present_queue_ || !fence ||
      device_->CheckLost(before)) return false;
#ifdef _WIN32
  present_queue_->waitForCommandFence(fence);
  return !device_->CheckLost(after);
#else
  const auto limit = std::chrono::duration_cast<std::chrono::nanoseconds>(ffx_fg::WaitLimit(kind));
  const bool ready = backend::vulkan::WaitFrameGenerationFence(fence, limit.count());
  if (device_->CheckLost(after)) return false;
  if (!ready) {
    pending_pacer_fence_ = fence;
    PacerTimedOut("GPU fence");
  }
  return ready;
#endif
}

void FrameGeneration::WaitUntil(int64_t target_us) {
#if defined(_WIN32)
  // A high-resolution waitable timer wakes a fraction of a millisecond after its time, where a sleep
  // on the 1 ms system timer can be 1.5 ms late (the frame limiter does the same,
  // hooks/frame_timing.cpp); it sleeps to 0.5 ms before the target and spins the rest.
  constexpr int64_t kSpinUs = 500;
  int64_t remaining = target_us - NowUs();
  if (remaining > kSpinUs + 100) {
    if (timer_) {
      LARGE_INTEGER due;
      due.QuadPart = -static_cast<LONGLONG>((remaining - kSpinUs) * 10);  // 100 ns units, relative
      if (SetWaitableTimerEx(static_cast<HANDLE>(timer_), &due, 0, nullptr, nullptr, nullptr, 0)) {
        WaitForSingleObject(static_cast<HANDLE>(timer_), 100);
      }
    } else if (remaining > 3000) {
      // No high-resolution timer (before Windows 10 1803): the system timer's granularity.
      std::this_thread::sleep_for(std::chrono::microseconds(remaining - 3000));
    }
  }
  while (NowUs() < target_us) {
    YieldProcessor();
  }
#else
  // Elsewhere: sleep to 1 ms before the target (a Linux sleep wakes about 50-100 us late, the timer
  // slack) and spin the rest.
  //
  //
  constexpr int64_t kSpinUs = 1000;
  const int64_t remaining = target_us - NowUs();
  if (remaining > kSpinUs + 100) {
    std::this_thread::sleep_for(std::chrono::microseconds(remaining - kSpinUs));
  }
  while (NowUs() < target_us) {
#if defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
  }
#endif
}

void FrameGeneration::PacerMain() {
  // Well ahead of the game's threads: the pacer's wake-ups set the spacing of the frames. On
  // Linux only raises the priority with RLIMIT_NICE or CAP_SYS_NICE (os/thread_priority.h).
  larecomp::os::SetCurrentThreadIntent(larecomp::os::ThreadIntent::kHigh);
  // thread_qos 2: HighQoS too (os/thread_qos.h; nothing when the setting is lower).
  if (const std::string qos_line = larecomp::os::TagCurrentThreadHighQos("frame generation pacer"); !qos_line.empty()) {
    REXLOG_INFO("{}", qos_line);
  }
#if defined(_WIN32)
  timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                  TIMER_ALL_ACCESS);
#endif
  int64_t idle_since_us = NowUs();
#ifndef _WIN32
  bool drain_submitted = false;
#endif
  for (;;) {
    Item item;
    {
      std::unique_lock lock(mu_);
      while (!abandon_pacer_.load()) {
#ifndef _WIN32
        // The driver call and its resources stay with this thread across a timeout.
        if (pending_pacer_fence_) {
          lock.unlock();
          if (!WaitFence(pending_pacer_fence_, ffx_fg::PacerWait::kDrainFence,
                         "frame generation pending fence wait", "after frame generation pending fence wait") &&
              pending_pacer_fence_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
          lock.lock();
          continue;
        }
        if ((stop_ || pause_) && queue_.empty() && !drain_submitted) {
          lock.unlock();
          DrainPresentQueue();
          drain_submitted = true;
          lock.lock();
          continue;
        }
#endif
        if (!queue_.empty() || stop_) break;
        if (pause_) {
          idle_ = true;
          cv_.notify_all();
          WaitForWork(lock, [this] { return !pause_ || stop_ || !queue_.empty(); });
          idle_ = false;
          continue;
        }
        WaitForWork(lock, [this] { return stop_ || pause_ || !queue_.empty(); });
      }
      if (abandon_pacer_.load() || queue_.empty()) {
#ifdef _WIN32
        // Include the live queue drain in StopPacer's deadline.
        if (!abandon_pacer_.load()) {
          lock.unlock();
          DrainPresentQueue();
          lock.lock();
        }
#endif
        running_ = false;
        cv_.notify_all();
        lock.unlock();
#if defined(_WIN32)
        if (timer_) {
          CloseHandle(static_cast<HANDLE>(timer_));
          timer_ = nullptr;
        }
#endif
        return;
      }
#ifndef _WIN32
      idle_ = false;
      drain_submitted = false;
#endif
      item = queue_.front();
      queue_.pop_front();
      busy_ = true;
      pacer_stats_.wait_frame_ms += double(NowUs() - idle_since_us) / 1000.0;
    }
    Process(item);
    {
      std::lock_guard lock(mu_);
      busy_ = false;
#ifdef _WIN32
      slot_free_[item.slot] = true;
#else
      slot_free_[item.slot] = pending_pacer_fence_ == nullptr;
#endif
      stalled_ = false;
      cv_.notify_all();
    }
    idle_since_us = NowUs();
  }
}

void FrameGeneration::Process(const Item& item) {
  Slot& slot = slots_[item.slot];
  // A shared queue: both copies go in now, behind this frame's work and ahead of the next frame's
  // (frame_generation.h "One graphics queue"). What is acquired here is presented below.
  Copy copies[2];
  bool copied[2] = {false, false};
#if !defined(LARECOMP_GPU_HAS_METAL)
  if (item.early_copy) {
    if (!pacer_timed_out_.load() && !FrameGenerationWindowHidden()) {
      if (item.has_generated) {
        copied[0] = CopyImage(slot.generated, 0, true, false, &copies[0]);
      }
      // With the first copy failed the real picture is left to the usual path: never a wait for
      // an image without a bound while one is held.
      if (!item.has_generated || copied[0]) {
        copied[1] = CopyImage(slot.real, 1, true, copied[0], &copies[1]);
      }
    }
    std::lock_guard lock(mu_);
    pacer_stats_.early_images += uint64_t(copied[0]) + uint64_t(copied[1]);
    pacer_stats_.late_images += uint64_t(copied[0] && !copied[1]);
    if (copied[0] && second_image_.Note(item.chain, copies[1].no_second_image)) {
      REXLOG_WARN("[gpu] frame generation: no second swap chain image came free for {} frames in a row; "
                  "each picture is now copied after its frame is done, until the swap chain is remade",
                  ffx_fg::SecondImage::kMissedLimit);
    }
    copies_pending_ = false;
    cv_.notify_all();
  }
#endif
  // The frame's work (and so both present images) is complete when its fence is.
  const int64_t fence_begin_us = NowUs();
  if (!WaitFence(slot.frame_done.get(), ffx_fg::PacerWait::kFrameFence,
                 "frame generation item fence wait", "after frame generation item fence wait")) return;
#ifndef _WIN32
  // Images already copied are presented, whatever has been asked for since.
  if (!copied[0] && !copied[1]) {
    if (pacer_timed_out_.load() || FrameGenerationWindowHidden()) return;
    std::lock_guard lock(mu_);
    if (stop_ || pause_) return;
  }
#endif
  const int64_t fence_wait_us = NowUs() - fence_begin_us;
  const double fence_ms = double(fence_wait_us) / 1000.0;
  for (uint32_t i = 0; i < 2; ++i) {
    if (!copied[i]) continue;
    const int64_t copy_begin_us = NowUs();
    if (!WaitFence(lanes_[i].fence.get(), ffx_fg::PacerWait::kCopyFence,
                   "frame generation copy fence wait", "after frame generation copy fence wait")) {
      std::lock_guard lock(mu_);
      ++pacer_stats_.failed;
      return;
    }
    std::lock_guard lock(mu_);
    pacer_stats_.copy_fence_ms += double(NowUs() - copy_begin_us) / 1000.0;
  }

  // The rendered interval as the pacer sees it: the time between the hand-overs of the last ten guest
  // frames, less the time the render thread waited for a free slot before each when the pacer caused
  // that wait (ffx_fg::PacingGap); a pause of over half a second starts the window again, a shorter
  // hitch stays in it.
  //
  // A wait of the pacer's own doing has to stay out. A pacer that is a little slower than
  // the pace it was given holds the render thread back (all slots full); the hand-overs are then as
  // far apart as the pacer's own presents, the delay made from them is half of that, and the pacer
  // is as slow as before or slower: the rate settles wherever a stall or a hitch left it (77 presents
  // a second on a 240 Hz display, with 63 s of slot waits in 89 s, before this). Without the wait the
  // interval is the pace the game would keep if the pacer kept up with it; the pacer, a little
  // faster than that by AMD's margin, never holds the render thread back, and the interval is exact.
  // CHECK: a run with frame generation on at 240 Hz (HALF DISPLAY, 116 rendered frames a second):
  // the summary's "paced from a rendered interval of" should read about 8.6 ms, the presents about
  // 4.3 ms apart, and the slot waits close to none.
  if (item.guest_frame) {
    if (last_handed_us_ != 0) {
      const int64_t raw = item.handed_us - last_handed_us_;
      // On Windows a wait for a back buffer is a wait for the screen, not for the GPU.
#if defined(_WIN32)
      const int64_t second_image_wait_us = 0;
#else
      const int64_t second_image_wait_us = copies[1].acquire_wait_us;
#endif
      const int64_t gap =
          ffx_fg::PacingGap(raw, item.slot_wait_us, fence_wait_us, second_image_wait_us);
      if (raw > 0 && raw < 500'000) {
        // A frame that took under a millisecond of its own says nothing about the pace.
        if (gap >= 1000) {
          intervals_[interval_next_] = gap;
          interval_next_ = (interval_next_ + 1) % kWindow;
          interval_count_ = std::min(interval_count_ + 1, kWindow);
        }
      } else {
        interval_count_ = 0;
        interval_next_ = 0;
      }
    }
    last_handed_us_ = item.handed_us;
  }
  // AMD's formula: the presents are half the rendered interval apart, less a tenth of its mean
  // deviation and 0.1 ms.
  int64_t delay_us = 0;
  double mean_interval_us = 0.0;
  if (interval_count_ >= 2) {
    double mean = 0.0;
    for (uint32_t i = 0; i < interval_count_; ++i) {
      mean += double(intervals_[i]);
    }
    mean /= double(interval_count_);
    double deviation = 0.0;
    for (uint32_t i = 0; i < interval_count_; ++i) {
      deviation += std::fabs(double(intervals_[i]) - mean);
    }
    deviation /= double(interval_count_);
    delay_us = std::max<int64_t>(int64_t(mean / 2.0 - 0.1 * deviation - 100.0), 0);
    mean_interval_us = mean;
  }
  {
    std::lock_guard lock(mu_);
    pacer_stats_.frame_fence_ms += fence_ms;
    ++pacer_stats_.items;
    if (mean_interval_us > 0.0) {
      ++pacer_stats_.paced_pairs;
      pacer_stats_.interval_sum_ms += mean_interval_us / 1000.0;
      pacer_stats_.delay_sum_ms += double(delay_us) / 1000.0;
    }
  }

  const int64_t now = NowUs();
  const bool recent = last_present_us_ != 0 && now - last_present_us_ < 500'000;
#ifdef _WIN32
  constexpr bool pace_from_attempts = true;
#else
  constexpr bool pace_from_attempts = false;
#endif
  const auto timing = ffx_fg::PresentPair<pace_from_attempts>(item.has_generated, delay_us, now, [&](bool* ok) {
    return PresentImage(copied[0] ? &copies[0] : nullptr, slot.generated, 0,
                        recent ? last_present_us_ + delay_us : now, 0, ok
#if defined(LARECOMP_GPU_HAS_METAL)
                        , item.metal_log
#endif
                        );
  });
  {
    std::lock_guard lock(mu_);
    pacer_stats_.generated_presents += timing.count_generated;
    if (timing.count_generated && std::exchange(report_next_generated_present_, false)) {
      REXLOG_INFO("[gpu] frame generation: presented a generated frame after swap chain loss");
    }
  }
  if (device_->IsLost()) return;
  bool real_presented;
  PresentImage(copied[1] ? &copies[1] : nullptr, slot.real, 1, timing.real_due, item.latency_frame,
               &real_presented
#if defined(LARECOMP_GPU_HAS_METAL)
               , item.metal_log
#endif
               );
}

bool FrameGeneration::CopyImage(HostImage& image, uint32_t lane_index,
                                [[maybe_unused]] bool try_acquire, [[maybe_unused]] bool second,
                                Copy* out
#if defined(LARECOMP_GPU_HAS_METAL)
                                , const metal_frame_log::Token& metal_log
#endif
                                ) {
  const auto fail = [&]() {
    std::lock_guard lock(mu_);
    ++pacer_stats_.failed;
    return false;
  };
  if (abandon_pacer_.load() || !device_ || device_->CheckLost("frame generation acquire") || !swap_chain_ ||
      swap_chain_->empty() || image.slot == kInvalidBindlessSlot) {
    return fail();
  }
  if (swap_chain_->width() != image.width || swap_chain_->height() != image.height) {
    // The window changed size between the painting and now: the render thread makes the chain again
    // (before it does, the image is dropped: nothing was acquired).
    return fail();
  }
  Lane& lane = lanes_[lane_index];
  uint32_t back = 0;
  const int64_t acquire_begin_us = NowUs();
  AcquireResult acquired = AcquireResult::kUnavailable;
#if !defined(LARECOMP_GPU_HAS_METAL)
#if defined(_WIN32)
  if (!try_acquire) {
    acquired = swap_chain_->Acquire(lane.acquire.get(), &back);
  } else
#endif
  {
    // A suspended compositor may have no image. Resize and shutdown must be able to park the pacer.
    // A second image held at once may never come free (the chain has too few): a short wait, then the
    // caller copies it after the first is presented.
    const auto acquire_start = Clock::now();
    while ((acquired = swap_chain_->Acquire(lane.acquire.get(), &back, PresentPath::kVulkanTryAcquire)) ==
           AcquireResult::kUnavailable) {
      if (device_->CheckLost("frame generation acquire retry")) return fail();
      if (second && Clock::now() - acquire_start >= std::chrono::milliseconds(50)) {
        out->no_second_image = true;
        out->acquire_wait_us = NowUs() - acquire_begin_us;
        return false;
      }
      if (ffx_fg::WaitExpired(ffx_fg::PacerWait::kAcquire, acquire_start, Clock::now())) {
        PacerTimedOut("image acquisition");
        return fail();
      }
      std::unique_lock lock(mu_);
      if (cv_.wait_for(lock, std::chrono::milliseconds(1),
          [this] { return stop_ || pause_ || FrameGenerationWindowHidden(); })) {
#ifndef _WIN32
        return false;
#else
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
      }
    }
  }
#else
  acquired = swap_chain_->Acquire(lane.acquire.get(), &back);
#endif
  if (acquired != AcquireResult::kAcquired) {
    device_->CheckLost("frame generation acquire failure");
    return fail();  // out of date: the render thread rebuilds the chain
  }
  if (abandon_pacer_.load() || device_->CheckLost("after frame generation acquire")) return fail();
  const int64_t record_begin_us = NowUs();
  // The copy: the present image texel for texel into the back buffer, a colour attachment write.
  plume::RenderCommandList* list = lane.list.get();
  plume::RenderTexture* target = swap_chain_->texture(back);
  list->begin();
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(target, plume::RenderTextureLayout::COLOR_WRITE));
  list->setFramebuffer(swap_chain_->framebuffer(back));
  const plume::RenderViewport viewport{0.0f, 0.0f, float(swap_chain_->width()),
                                       float(swap_chain_->height())};
  list->setViewports(&viewport, 1);
  const plume::RenderRect scissor(0, 0, int32_t(swap_chain_->width()), int32_t(swap_chain_->height()));
  list->setScissors(&scissor, 1);
  passes_->Bind(list);
  list->setPipeline(copy_pipeline_.get());
  CopyPush push{image.slot};
  list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  list->drawInstanced(3, 1, 0, 0);
  list->setFramebuffer(nullptr);
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(target, plume::RenderTextureLayout::PRESENT));
  list->end();
#if defined(LARECOMP_GPU_HAS_METAL)
  out->metal_copy = metal_log ? metal_frame_log::TrackCopy(list) : nullptr;
#endif
  plume::RenderCommandSemaphore* waits[] = {lane.acquire.get()};
  plume::RenderCommandSemaphore* signals[] = {swap_chain_->render_semaphore(back)};
  const plume::RenderCommandList* lists[] = {list};
  present_queue_->executeCommandLists(lists, 1, waits, 1, signals, 1, lane.fence.get());
  out->back = back;
  if (second) out->acquire_wait_us = record_begin_us - acquire_begin_us;
  {
    std::lock_guard lock(mu_);
    pacer_stats_.acquire_ms += double(record_begin_us - acquire_begin_us) / 1000.0;
    pacer_stats_.copy_record_ms += double(NowUs() - record_begin_us) / 1000.0;
  }
  return true;
}

int64_t FrameGeneration::PresentImage(const Copy* ready, HostImage& image, uint32_t lane_index,
                                      int64_t due_us, uint64_t latency_frame, bool* ok
#if defined(LARECOMP_GPU_HAS_METAL)
                                      , const metal_frame_log::Token& metal_log
#endif
                                      ) {
  *ok = false;
  const auto fail = [&]() {
    std::lock_guard lock(mu_);
    ++pacer_stats_.failed;
    return int64_t(0);
  };
  Copy own;
  double copy_fence_ms = 0.0;
  if (!ready) {
    if (pacer_timed_out_.load() || FrameGenerationWindowHidden()) return 0;
    if (!CopyImage(image, lane_index, false, false, &own
#if defined(LARECOMP_GPU_HAS_METAL)
                   , metal_log
#endif
                   )) return 0;
    const int64_t fence_begin_us = NowUs();
    if (!WaitFence(lanes_[lane_index].fence.get(), ffx_fg::PacerWait::kCopyFence,
                   "frame generation copy fence wait", "after frame generation copy fence wait")) {
      return fail();  // the acquired image stays with the swap chain for teardown
    }
    copy_fence_ms = double(NowUs() - fence_begin_us) / 1000.0;
    ready = &own;
  }
  const uint32_t back = ready->back;
  const int64_t wait_begin_us = NowUs();

  WaitUntil(due_us);
  if (abandon_pacer_.load() || device_->CheckLost("frame generation present")) return fail();
  // The time a present counts at is the start of the call: a Present that blocks (FIFO, the display's
  // queue full) must not push the next present's time later by as long as it blocked, or the cost of
  // every present would be added to the pace (the second way, with the rendered interval measured
  // from the render thread's own waits, that the pacer fell behind the game; the fork's pacer takes
  // the start too).
  const int64_t present_begin_us = NowUs();
  if (latency_frame != 0) {
    latency::OnPresentBegin(latency_frame);
  }
  const bool presented = swap_chain_->Present(back
#if defined(LARECOMP_GPU_HAS_METAL)
      , PresentPath::kDefault, nullptr, metal_log, lane_index == 0, ready->metal_copy
#endif
      ) == PresentResult::kPresented;
  if (latency_frame != 0) {
    latency::OnPresentEnd(latency_frame);
  }
  const int64_t present_end_us = NowUs();
  if (!presented) {
    fail();
    if (device_->CheckLost("frame generation present failure")) return 0;
    last_present_us_ = present_begin_us;
    return present_begin_us;
  }
  if (const auto session = performance::ActiveSession()) {
    performance::Publish(session, performance::Present{
        present_begin_us * 1000, performance::Mode::kFsr, lane_index == 0});
  }
  {
    std::lock_guard lock(mu_);
    ++pacer_stats_.presents;
    ++pacer_stats_.images;
    pacer_stats_.copy_fence_ms += copy_fence_ms;
    pacer_stats_.timer_ms += double(present_begin_us - wait_begin_us) / 1000.0;
    pacer_stats_.present_ms += double(present_end_us - present_begin_us) / 1000.0;
    if (present_begin_us - due_us > 1000) {
      ++pacer_stats_.late;
    }
    if (last_present_us_ != 0) {
      const int64_t gap_us = present_begin_us - last_present_us_;
      const double gap = double(gap_us) / 1000.0;
      pacer_stats_.gap_max_ms = std::max(pacer_stats_.gap_max_ms, gap);
      if (gap_us < 500'000) {
        pacer_stats_.gap_sum_ms += gap;
        ++pacer_stats_.gaps;
        const uint32_t bucket = gap < 3.0 ? 0 : gap < 5.0 ? 1 : gap < 7.0 ? 2 : gap < 10.0 ? 3
                                                                : gap < 20.0 ? 4 : 5;
        ++pacer_stats_.gap_buckets[bucket];
      } else {
        ++pacer_stats_.gap_stalls;
      }
    }
  }
  last_present_us_ = present_begin_us;
  *ok = true;
  return present_begin_us;
}

}  // namespace mcla::gpu

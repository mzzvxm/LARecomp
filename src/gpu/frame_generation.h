#pragma once
#if defined(LARECOMP_GPU_HAS_METAL)
#include "metal_frame_log.h"
#endif
// ===========================================================================
// MCLA GPU renderer -- FSR 3.1 frame generation
// ===========================================================================
// An interpolated frame between every two the game renders, shown half a frame before the real one,
// made by AMD's FSR 3.1 frame generation (frame_generation_ffx.h) in its manual mode: no swap chain
// wrapper of AMD's, the renderer paints the images and presents them itself. On any vendor's GPU,
// with or without an upscaler, on D3D12 and on Vulkan.
//
// The setting. mcla_gpu_frame_generation is off, fsr31 or metalfx; it is live, taken at a frame boundary
// (Renderer::ApplyFrameGenerationSetting). It is offered (the pause menu row, gpu.h
// GetFrameGenerationAvailability) only where the runtime says it can run here.
//
// The frame, on the render thread (Renderer::ExecutePresentGenerated), for a guest frame:
//   1. the real frame is painted as it always is (the front buffer through the display table, FSR1,
//      the overlay) but into a "present image" of the swap chain's format and size, not into a back
//      buffer;
//   2. when the frame can be generated (below) Generate() makes the generated one: the scene of the
//      frame (the 8-bit hudless colour of FrameLayers, or HDR stage 3's float scene) is scaled to the
//      generation size into an RGBA16F image, FFX interpolates from the previous such image to this
//      one with this frame's depth, motion vectors, jitter and camera (all the temporal system keeps,
//      temporal.h), and the UI layer of FrameLayers is composed over the result in the game's code
//      values, as the real frame composes it; that image is painted through the same present path
//      (display table, FSR1, overlay) into the pair's second present image;
//   3. the frame's list is submitted (on the render queue), then an empty list with a fence of the
//      slot's own (the fence signals once everything submitted before it has completed), and the pair
//      is handed to the pacer.
//
// Frames that are NOT generated (the real frame alone is shown, and the next generation starts afresh):
// no 3D scene or no anchor this frame (menus, the pause menu and the map, loading, movies), the
// frame layers not valid or not the front buffer's picture, HDR debug views and the HDR test
// pattern, the depth or vectors of the frame missing, a history that starts again (a camera cut, a
// size change, a gap; the first frame after the setting went on or the context was made), an idle
// present (the guest did not swap), a context that is not ready yet.
//
// The pacer thread (one, started when the setting goes on): for a pair it waits (on the CPU) for the
// frame's fence, then for each image it acquires a swap chain image, copies the present image into it
// with a pass of its own on the present queue, waits until the time the image is due, and presents. Pacing is AMD's: the presents are half the
// rendered interval apart, less a tenth of the mean deviation of that interval and 0.1 ms (the
// formula of AMD's FidelityFX frame interpolation swap chain, MIT), by a high-resolution waitable
// timer and a short spin; the generated image goes out first and not before the last present plus
// that, the real one after it. The rendered interval is the time between the render thread's
// hand-overs of the last ten guest frames, less the time it waited for a free slot before each when
// the pacer found the frame already drawn (ffx_fg::PacingGap), and a present's time is the start of
// its Present call: both keep the pacer's own slowness out of the pace it is given (a feedback that
// held the rate at 77 presents a second on a 240 Hz display, where 232 were wanted: Process,
// PresentImage). TakeSummary says where the pacer thread's time goes.
// Presents are FIFO (no tearing; with variable refresh the display follows);
// mcla_gpu_frame_generation_tearing asks for immediate presents instead. Never MAILBOX: it could
// replace a generated image with the real one before it is shown.
//
// Queues and threads. The swap chain is made on a second DIRECT queue of its own
// (the present queue) while frame generation runs, and on the render queue otherwise: a present on
// the render queue would sit behind the next frame's work. Plume's Vulkan queues are virtual ones
// that share a locked VkQueue only when the family has none to spare (they do on NVIDIA; CHECK on
// AMD and Intel); its D3D12 queues are separate ID3D12CommandQueues. The render thread never touches
// the swap chain while the pacer runs, except for the HDR metadata (a lock in SwapChain) and the
// calls that recreate or resize it, which pause the pacer first (PausePacer) and wait the present
// queue idle. The hand-over of a present image between the queues is by the CPU, not by a
// semaphore: Plume waits a semaphore at the colour attachment stage only, which would not guard a
// shader's read of the image, so the pacer waits for the frame's fence and only then submits the copy
// (its own acquire semaphore is the only one it waits on, and the copy writes the back buffer as a
// colour attachment, which that wait does guard). The pair's slot comes back to the render thread
// after the pacer has seen the copy's fence.
//
// One graphics queue (RADV: the present queue is the render queue's VkQueue). A copy submitted after
// the frame's fence would then run behind the whole next frame, and the pacer's present and the
// render thread's slot with it. So the pacer copies BOTH pictures as soon as the pair is handed over,
// without waiting for the frame: submission order on the one queue puts them after this frame's work
// (the frame's list leaves the present images in SHADER_READ with a barrier) and before the next
// frame's, which the render thread does not submit until the copies are in (WaitForCopies). The pacer
// then holds two back buffers, so the chain gets one more (swap_chain.cpp); when a second image
// cannot be had, that picture is copied after the first is presented, as with a queue of its own, and
// after a few such pairs in a row the chain goes back to that way altogether (ffx_fg::SecondImage).
//
// Back-pressure: two slots. ExecutePresentGenerated takes a free slot before it records the present
// images and waits for one up to a second; after that (the pacer is stalled) it does not wait again
// until the pacer has taken a pair, and the frames that found none are dropped (counted, logged).
//
// The frame cap counts rendered frames: mcla_gpu_frame_generation_fps_limit (-1 HALF DISPLAY, the
// default: the floor of 97% of half the display's refresh rate, only where the display is 100 Hz or
// more, else the player's fps_limit applies; 0 uncapped; or N rendered frames, 2N shown) replaces
// fps_limit in the frame limiter while frame generation runs (gpu.h FrameGenerationFpsLimit).
//
// Memory: the present images (4 at the window's size, the swap chain's format), the scene image, the
// generated image and the composed image (RGBA16F at the generation size) and FFX's own context
// (hundreds of MB at 4K). After kReleaseAfterFrames guest frames in a row with nothing generated the
// context and the generation images are released until there is something to generate again; the
// present images and the pacer go with the setting.
//
// The renderer has no ledger of its video memory. The budget (vram_budget.h) reads the use the OS
// reports for the process, which holds all of this already; a texture made through Device that does
// not fit is noted there (Device::NoteFailed), which makes the budget release what the caches can
// make again; and what a cache retires is told to the device (NoteReleased). The images here are
// made through Device, so those two cover them. What the device cannot see is FFX's context, which
// the runtime makes itself, and what nothing checks is whether all of it fits before it is asked
// for: an allocation that does not fit would make the budget release the caches' textures and EDRAM
// targets, or the OS page them out, to make room for an extra. So frame generation asks first:
//   - when it is to be switched on (Poll), for the present images, the generation images, the
//     context and the groundwork it asks the frame layers and the temporal system for (the generated
//     frame at the size of the window, the most it can be), and
//   - when the generation needs a context of another size or a new one (Generate), for that and
//     the generation images at their exact size,
// against VideoMemoryBudget::HasRoomFor: the use plus what it needs must stay under the line where
// the budget's response starts. The context's size is not known before it exists (the runtime
// answers only for a context), so it is estimated from the last context the runtime made and
// reported on, scaled by the generated frame's size (FrameGenerationBackend::EstimateContextBytes;
// the probe's small context at 1280x720 is the first measurement).
// Where it does not fit, nothing is made and nothing else is released: frame generation is off (the
// swap chain goes back to the render queue, or is never moved), the log says what it needed and
// what is in use once, the pause menu row says NO ROOM (gpu.h FrameGenerationAvailability::no_room
// and `why`), and it looks again after 2 s, then 4, 8 and so on up to a minute; when there is room
// it switches on by itself, as if the setting had just been chosen. A context the runtime itself
// refuses for want of memory, or present or generation images that cannot be made, count the same
// way: no room, not a failure of the session. The budget's own lines name what frame generation
// holds (VideoMemoryBudget::AddHolder).
//
// The vendor's latency reducer is forced on while frame generation runs (latency.cpp). The presents'
// reducer markers are the pacer's (latency.h).
//
// Threading: everything on the render thread except the pacer's own functions; Initialize and
// Shutdown on the thread that owns the renderer's lifecycle (the latter with the GPU idle, after the
// render thread stopped); StopPacer from that thread too, before the swap chain goes.
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//  - the display's refresh rate comes from its current mode (EnumDisplaySettings); variable refresh
//    is not detected, so only the 100 Hz rule decides HALF DISPLAY;
//  - HDR: the float scene's compress and expand pair (fg_prepare_ps, fg_compose_ps), the extended-code
//    present of the composed image, an HDR switch while it runs (the copy pass for the new format);
//  - D3D12 with Streamline: its swap chain wrapper goes in at the first present, which is the pacer's
//    now (temporal_dlss.h); Reflex: the present markers and VkPresentIdKHR on the pacer thread;
//  - mcla_gpu_present_wait is ignored while it runs;
//  - the video memory checks (Memory, above): that the context's reported size at 1280x720 (the log
//    line "context for 1280x720 ... about N MB") scaled to the real size lands near the size the real
//    context reports (the estimate and the real figure are both in the log), that the OS use after
//    switching on grows by about what the check asked for (the periodic "VRAM x of y MiB (held: ...
//    frame generation N)" line, before and after), that on a card with too little room (a pretended
//    small budget) the row says NO ROOM, nothing else is released
//    ("[gpu] video memory: released" stays quiet) and it switches on once room is made, that
//    FFX_API_RETURN_ERROR_MEMORY is what the runtime answers when the card is full (the
//    "ran out of video memory" line), and that nothing here fights the budget's response: no switch
//    on and off in a row near the line;
//  - the context's destruction is told to the device (NoteReleased) on the worker thread: the atomics
//    only, no lock.
// ===========================================================================

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <plume_render_interface.h>

#include "frame_generation_ffx.h"
#include "frame_generation_ffx_rules.h"
#include "frame_generation_switch.h"
#if defined(__APPLE__)
#include "metal_frame_generation_history.h"
#endif
#include "host_passes.h"
#include "render_scale.h"
#include "textures.h"

namespace mcla::gpu {

bool FrameGenerationWindowHidden();

class Device;
class FrameLayers;
class FrameRing;
class PassTiming;
class SwapChain;
class TemporalSystem;

class FrameGeneration {
  friend struct FrameGenerationSlotFailureTest;
 public:
  // Pairs of present images in flight: one being shown by the pacer, one being painted.
#if defined(__APPLE__)
  // Keep a pair available while the previous pair is still being presented.
  static constexpr uint32_t kSlots = 4;
#else
  static constexpr uint32_t kSlots = 2;
#endif
  // Guest frames in a row with nothing generated before the context and the images are released
  // (20 s at 60 fps, as FrameLayers).
  static constexpr uint32_t kReleaseAfterFrames = 1200;
  // How long the render thread waits for a free slot before it calls the pacer stalled.
  static constexpr std::chrono::milliseconds kStallTimeout{1000};

  // A pair of present images, a slot's.
  struct Pair {
    uint32_t index = 0;
    HostImage* generated = nullptr;
    HostImage* real = nullptr;
#if defined(LARECOMP_GPU_HAS_METAL)
    metal_frame_log::Token metal_log;
#endif
  };

  // What Generate needs of the present about to be recorded.
  struct GenerateArgs {
    // Allocation failures belong to the renderer output, not the generation image.
    explicit GenerateArgs(Scale output)
        : output_width(output.Edge(kAssumedScreenWidth)),
          output_height(output.Edge(kAssumedScreenHeight)) {}
    bool guest_frame = false;          // a guest present (not an idle one)
    TextureKey front;                  // the front buffer's key (PresentPass::front_key)
    uint32_t front_width = 0;          // ... and the size the present reads of it, host pixels
    uint32_t front_height = 0;
    uint32_t window_width = 0;         // the swap chain's size
    uint32_t window_height = 0;
    uint32_t output_width;             // the renderer's output, for allocation-failure state
    uint32_t output_height;
  };
  // What a generated frame is, for the present pass: the composed image (RGBA16F, the game's code
  // values, UI included) and whether the scene in it was HDR stage 3's float scene.
  struct Generated {
    const HostImage* image = nullptr;
    bool float_scene = false;
  };

  FrameGeneration();
  ~FrameGeneration();
  FrameGeneration(const FrameGeneration&) = delete;
  FrameGeneration& operator=(const FrameGeneration&) = delete;

  // After the swap chain, the passes and the temporal system exist (the lifecycle thread, before the
  // render thread starts): makes the backend and probes it on a worker thread. Never fails the
  // renderer; the setting simply is not offered when nothing can run.
  void Initialize(Device& device, FrameRing& frames, HostPasses& passes, PassTiming& pass_timing,
                  FrameLayers& layers, TemporalSystem& temporal, SwapChain& swap_chain);
  // GPU idle, after the pacer was stopped.
  void Shutdown();
  // After the render thread stopped, before anything waits the GPU idle or goes: the pacer drains
  // what it holds and its thread ends.
  bool StopPacer(std::chrono::milliseconds limit = ffx_fg::WaitLimit(ffx_fg::PacerWait::kStop));
  // A stop timed out and the pacer can still use the swap chain.
  bool PacerStopPending();
  void AbandonPacer();
  // After AbandonPacer, verify that no more presents or acquires refer to the window.
  bool WaitForAbandonedPacer(std::chrono::milliseconds limit);

  // ---- the setting, at a frame boundary (no list open) --------------------------------------
  using Change = FrameGenerationChange;
  // Reads the setting and what the runtime says, publishes both (the menu reads them), asks the
  // temporal system for the vectors and the frame layers for their layers while the setting is on,
  // and says which way the renderer should switch the swap chain.
  Change Poll(bool can_switch_on);
  // kOn, before the swap chain is made again: the present queue, its lists and fences, the copy
  // pipeline for `format`. False (logged, frame generation off for the session) when one cannot be
  // made.
  bool PrepareSwitchOn(plume::RenderFormat format);
  // The queue the swap chain is made on: the present queue while frame generation runs (after
  // PrepareSwitchOn), else null (the render queue).
  plume::RenderCommandQueue* present_queue() const { return active_ || switching_on_ ? present_queue_.get() : nullptr; }
  // The present queue goes (frame generation is off and the swap chain is not on it any more, or the
  // swap chain is gone): after SwapChain::Shutdown at the renderer's shutdown, and after a switch off.
  void ReleaseQueue();
  // After the swap chain was made again, rebuilt or resized, with the pacer paused: the present
  // images and the copy pass follow its format and size (the images are made again at the next slot).
  void OnSwapChainChanged();
  // Whether the swap chain asks for vsync: frame generation presents FIFO (or immediate with
  // mcla_gpu_frame_generation_tearing).
  bool WantsVsync() const;
  // The pacer parks until ResumePacer. On a live device the present queue drains before the
  // render thread recreates or resizes the swap chain. No-op while the pacer does not run.
  bool PausePacer();
  void ResumePacer();
  bool PresentationBlocked() const {
    return active_ && (pacer_timed_out_.load() || FrameGenerationWindowHidden() || recovery_.window_pause);
  }
  void NoteRealPresent(bool ok);
  void ReportNextGeneratedPresent();
  // A successful park pauses the pacer for the life of the scope.
  // An unfinished park leaves the request in place for the next boundary.
  class PauseScope {
   public:
    explicit PauseScope(FrameGeneration& fg) : fg_(fg), parked_(fg.PausePacer()) {}
    ~PauseScope() { if (parked_) fg_.ResumePacer(); }
    explicit operator bool() const { return parked_; }
    PauseScope(const PauseScope&) = delete;
    PauseScope& operator=(const PauseScope&) = delete;

   private:
    FrameGeneration& fg_;
    bool parked_;
  };
  // After the swap chain was made again (`ok`: it exists on the queue asked for): kOn starts the
  // pacer, kOff stops it and releases what frame generation held; a failure leaves it off for the
  // session. The pacer is paused (or not running) when this is called.
  void CompleteSwitch(Change change, bool ok);

  // True while frame generation runs: the swap chain is on the present queue and the pacer takes
  // every present. The frame's presents go through ExecutePresentGenerated.
  bool active() const { return active_; }

  // ---- per frame, on the render thread -----------------------------------------------------
  // The pair a present is painted into, after the swap chain has width x height of `format`. False
  // when no slot is free (the pacer is stalled, the frame is dropped) or the images could not be
  // made.
  bool AcquireSlot(uint32_t width, uint32_t height, plume::RenderFormat format,
                   uint32_t output_width, uint32_t output_height, Pair* out);
  // The slot goes back unused (the frame was dropped before its submission).
  void ReturnSlot(const Pair& pair);
  // Outside a render pass, after the real frame's present pass was recorded and before the
  // generated one's: when this frame can be generated, makes its generated image (the scene scaled,
  // the interpolation, the UI composed over it) and returns it. The `image` is null when it cannot or
  // is not to be shown (then the real frame alone goes out).
  Generated Generate(plume::RenderCommandList* list, const GenerateArgs& args);
  // After the frame's list was submitted on the render queue: the slot's fence is signalled behind it
  // and the pair goes to the pacer. `latency_frame` is the frame's id for the latency reducer's
  // present markers (0: none). Returns false (the slot is free again, nothing will be shown) when the
  // submission could not be made.
  bool Submit(const Pair& pair, bool has_generated, uint64_t latency_frame, bool guest_frame);
  // Before the render thread submits a frame's list: with a shared queue, waits (up to a second)
  // until the pacer has submitted the copies of the pair before it. Returns at once otherwise.
  void WaitForCopies();

  // Video memory frame generation holds now (images, the context as the runtime reports it).
  uint64_t HeldBytes() const;
  std::string TakeSummary();

 private:
  bool EnsureGenerationImages(uint32_t width, uint32_t height, uint32_t output_width,
                              uint32_t output_height, plume::RenderFormat format,
                              plume::RenderTextureFlags output_flags);
  struct Slot {
    HostImage generated;
    HostImage real;
    // An empty list the render thread executes on the render queue behind the frame, and the fence it
    // signals: complete when the frame's work (the present images included) is.
    std::unique_ptr<plume::RenderCommandList> marker;
    std::unique_ptr<plume::RenderCommandFence> frame_done;
  };
  struct Item {
#if defined(LARECOMP_GPU_HAS_METAL)
    metal_frame_log::Token metal_log;
#endif
    uint32_t slot = 0;
    bool has_generated = false;
    uint64_t latency_frame = 0;
    bool guest_frame = false;
    bool early_copy = false;  // copy both pictures at once (a shared queue, above)
    uint64_t chain = 0;       // the swap chain's display_revision at the hand-over
    int64_t handed_us = 0;
    // How long the render thread waited for a free slot since the last guest frame was handed over:
    // left out of the rendered interval the pacer paces from, unless the GPU was behind
    // (ffx_fg::PacingGap).
    int64_t slot_wait_us = 0;
  };
  // One acquire semaphore, copy list and fence for each present in flight on the pacer's side.
  struct Lane {
    std::unique_ptr<plume::RenderCommandSemaphore> acquire;
    std::unique_ptr<plume::RenderCommandList> list;
    std::unique_ptr<plume::RenderCommandFence> fence;
  };

  // A picture copied into a back buffer and submitted, not yet presented.
  struct Copy {
    uint32_t back = 0;
    bool no_second_image = false;  // CopyImage gave up: no second back buffer came free
    int64_t acquire_wait_us = 0;   // as the second image of a pair: how long its buffer took
#if defined(LARECOMP_GPU_HAS_METAL)
    metal_frame_log::CopyToken metal_copy{};
#endif
  };

  // ---- setting and state
  bool WantedBySetting() const;
  void UpdateDisplayRefresh();
  void Publish(bool wanted);
  void UpdateRecovery(bool selected);
  void ReleaseResources(const char* why);
  // Nothing was generated for this guest frame; after kReleaseAfterFrames in a row the context and
  // the generation images go.
  void NoteNotGenerated();
  bool MakeGenerationPasses();

  // ---- video memory (see Memory above)
  // The size of the generated frame for a picture of src_w x src_h shown in a window of window_w x
  // window_h: the picture's, or the window's where that is smaller.
  static void GenerationSize(uint32_t src_w, uint32_t src_h, uint32_t window_w, uint32_t window_h,
                             uint32_t* gen_w, uint32_t* gen_h);
  // Empty when `request`'s three generation images, `other_bytes` more of images and AMD's context
  // (estimated) fit under the budget's line now, else one plain sentence saying what it needs and
  // what is in use. `figures`, when given, gets that account in either case.
  std::string MemoryProblem(const FgContextRequest& request, uint64_t other_bytes,
                            std::string* figures = nullptr) const;
  // The same for switching on, at the size of the window or of the last picture: with the present
  // images and the groundwork (frame layers, depth and vectors) that the others make for it.
  std::string SwitchOnProblem(std::string* figures = nullptr) const;
  // Switching on: whether it fits (looked at when first wanted and again after a wait that doubles).
  bool RoomToSwitchOn();
  // Off for want of room (frame_generation.h Memory): remembered, logged once, published.
  void BlockForMemory(const std::string& problem);
  void ClearMemoryBlock();
  // `bytes` of images could not be made. True (and off for want of room) unless the card reports
  // plenty of free video memory, in which case the cause is another one that waiting would not cure.
  bool ImagesFailed(const char* what, uint64_t bytes);

  // ---- the pacer
  bool MakeQueue(plume::RenderFormat format);
  void PacerMain();
  template <class Ready>
  void WaitForWork(std::unique_lock<std::mutex>& lock, Ready ready) {
#ifdef _WIN32
    cv_.wait(lock, ready);
#else
    cv_.wait_for(lock, ffx_fg::WaitLimit(ffx_fg::PacerWait::kPause), ready);
#endif
  }
  void Process(const Item& item);
  // Acquires a back buffer and submits the copy of `image` into it with the lane's list and fence.
  // `second` is a second buffer held at once: no free one within 50 ms is not an error then.
  bool CopyImage(HostImage& image, uint32_t lane, bool try_acquire, bool second, Copy* out
#if defined(LARECOMP_GPU_HAS_METAL)
                 , const metal_frame_log::Token& metal_log
#endif
                 );
  // One present image: CopyImage and the wait for the copy (unless `ready` has been through both
  // already), the wait for the time it is due, present.
  // Returns when the Present call started, or zero if no call was made or it found device loss.
  int64_t PresentImage(const Copy* ready, HostImage& image, uint32_t lane, int64_t due_us, uint64_t latency_frame,
                       bool* ok
#if defined(LARECOMP_GPU_HAS_METAL)
                       , const metal_frame_log::Token& metal_log
#endif
                       );
  bool DrainPresentQueue();
  bool WaitFence(plume::RenderCommandFence* fence, ffx_fg::PacerWait kind,
                 const char* before, const char* after);
  void PacerTimedOut(const char* wait, bool even_if_hidden = false);
#ifndef _WIN32
  plume::RenderCommandFence* pending_pacer_fence_ = nullptr;
#endif
  void WaitUntil(int64_t target_us);
  static int64_t NowUs();

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  HostPasses* passes_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  FrameLayers* layers_ = nullptr;
  TemporalSystem* temporal_ = nullptr;
  SwapChain* swap_chain_ = nullptr;
  std::unique_ptr<FrameGenerationBackend> backend_;

  // The setting's state (render thread).
  bool active_ = false;
  bool failed_ = false;        // switching on could not be done: off for the session
  bool wanted_ = false;        // last read of the setting with the runtime able
  bool logged_unavailable_ = false;
  // No room for it (Memory above): set by Poll's check, by Generate and AcquireSlot, or by the
  // backend running out; cleared when it fits again or the setting goes off.
  bool memory_blocked_ = false;
  bool memory_logged_ = false;        // this episode was logged
  std::string memory_reason_;
  std::chrono::steady_clock::time_point memory_retry_{};
  static constexpr std::chrono::seconds kMemoryRetryFirst{2};
  static constexpr std::chrono::seconds kMemoryRetryMax{60};
  std::chrono::seconds memory_delay_ = kMemoryRetryFirst;
  uint32_t last_source_[2] = {};      // the picture the last generation saw, for the estimate
  bool have_request_ = false;         // a context was asked of the backend for `requested_`
  FgContextRequest requested_;
  uint32_t refresh_hz_ = 0;
  std::chrono::steady_clock::time_point refresh_read_{};
  bool initialized_ = false;
  bool switching_on_ = false;  // PrepareSwitchOn done, the swap chain not yet on the present queue

  // The passes (made on the first switch on).
  std::unique_ptr<plume::RenderShader> prepare_shader_;
  std::unique_ptr<plume::RenderShader> compose_shader_;
  std::unique_ptr<plume::RenderShader> copy_shader_;
  std::unique_ptr<plume::RenderPipeline> prepare_pipeline_;
  std::unique_ptr<plume::RenderPipeline> compose_pipeline_;
  std::unique_ptr<plume::RenderPipeline> copy_pipeline_;  // for the swap chain's format
  plume::RenderFormat copy_format_ = plume::RenderFormat::UNKNOWN;

  // The images of the generation (render thread): the scene scaled to the generation size, FFX's
  // output, and the generated frame with the UI over it.
  HostImage color_;
  HostImage generated_;
  HostImage composed_;
  uint64_t frame_id_ = 0;        // FFX's frame counter: one more for each frame it was given
  uint64_t last_generated_frame_ = ~uint64_t(0);  // the guest frame of the last generation
#if defined(__APPLE__)
  MetalFrameGenerationHistory metal_history_;
#endif
  uint32_t idle_guest_frames_ = 0;
  bool released_ = false;

  // The slots and the hand-over.
  Slot slots_[kSlots];
#if defined(__APPLE__)
  bool slot_free_[kSlots] = {true, true, true, true};
#else
  bool slot_free_[kSlots] = {true, true};
#endif
  bool slot_images_ready_[kSlots] = {false, false};
  uint32_t slot_cursor_ = 0;
  bool stalled_ = false;         // a wait for a slot ran out: no more waiting until the pacer takes one
  int64_t pending_slot_wait_us_ = 0;  // waited for slots since the last guest frame was handed over

  // The pacer.
  std::unique_ptr<plume::RenderCommandQueue> present_queue_;
  Lane lanes_[2];
  bool shared_queue_ = false;   // the present queue and the render queue are one native queue
  bool early_copy_ = false;     // shared_queue_, and the copies go ahead of the next frame
  ffx_fg::SecondImage second_image_;  // under mu_
  bool copies_pending_ = false;  // under mu_: a pair is handed over whose copies are not yet in
  std::unique_ptr<plume::RenderCommandList> idle_list_;
  std::unique_ptr<plume::RenderCommandFence> idle_fence_;
  std::thread thread_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Item> queue_;
  bool stop_ = false;
  bool pause_ = false;
  bool idle_ = false;           // the pacer is parked for a pause
  bool busy_ = false;           // the pacer is processing an item
  bool running_ = false;        // the thread exists
  std::atomic<bool> abandon_pacer_{false};  // terminal shutdown retains all pacer resources
  std::atomic<bool> pacer_timed_out_{false};
  ffx_fg::PacerRecovery recovery_;
  // The pacer's own state (its thread only).
  int64_t last_present_us_ = 0;
  int64_t last_handed_us_ = 0;
  static constexpr uint32_t kWindow = 10;
  int64_t intervals_[kWindow] = {};
  uint32_t interval_count_ = 0;
  uint32_t interval_next_ = 0;
  void* timer_ = nullptr;        // the high-resolution waitable timer (HANDLE)

  struct Stats {
    uint64_t guest_frames = 0;
    uint64_t generated = 0;           // generated frames handed over
    uint64_t not_generated_context = 0;   // the context was not ready (or being made)
    uint64_t not_generated_memory = 0;    // no room for the images or the context
    uint64_t not_generated_frame = 0;     // the frame had nothing to generate from
    uint64_t not_generated_reset = 0;     // the history starts again
    uint64_t dropped = 0;             // frames dropped: no slot in time
    uint64_t slot_waits = 0;
    double slot_wait_ms = 0.0;
    uint64_t copy_waits = 0;          // frames held before submission for the pacer's copies
    double copy_wait_ms = 0.0;
    uint64_t handed_while_busy = 0;   // pairs handed over while the pacer was still on the one before
  };
  Stats stats_;
  // The pacer's counters (its thread writes, the summary reads under mu_).
  struct PacerStats {
    uint64_t presents = 0;
    uint64_t generated_presents = 0;
    uint64_t late = 0;                // presents more than 1 ms after their time
    uint64_t failed = 0;
    uint64_t early_images = 0;        // copied ahead of the next frame (a shared queue)
    uint64_t late_images = 0;         // ... wanted so, and no second back buffer: copied late
    // The time between the starts of consecutive Present calls (the gaps of a pause of over half a
    // second are counted apart, not summed).
    double gap_sum_ms = 0.0;
    double gap_max_ms = 0.0;
    uint64_t gaps = 0;
    uint64_t gap_stalls = 0;
    // Gaps by length: under 3 ms, 3 to 5, 5 to 7, 7 to 10, 10 to 20, 20 and over (up to half a second).
    static constexpr uint32_t kGapBuckets = 6;
    uint64_t gap_buckets[kGapBuckets] = {};
    // What the pacing was made from, one pair at a time: the rendered interval (the mean of the
    // window) and the delay between presents that came of it.
    uint64_t paced_pairs = 0;
    double interval_sum_ms = 0.0;
    double delay_sum_ms = 0.0;
    // Where the pacer thread's time goes (milliseconds, summed).
    double wait_frame_ms = 0.0;       // idle: no pair handed to it
    double frame_fence_ms = 0.0;      // the CPU wait for the pair's frame on the render queue
    double acquire_ms = 0.0;          // Acquire of a back buffer
    double copy_record_ms = 0.0;      // recording and submitting the copy
    double copy_fence_ms = 0.0;       // the CPU wait for the copy on the present queue
    double timer_ms = 0.0;            // waiting for the time a present is due (timer and spin)
    double present_ms = 0.0;          // the Present call (FIFO blocks here when the display's queue is full)
    uint64_t images = 0;              // images that went through the steps above
    uint64_t items = 0;               // pairs the pacer took
  };
  PacerStats pacer_stats_;
  bool report_next_generated_present_ = false;  // under mu_
  std::chrono::steady_clock::time_point summary_begin_{};  // the summary's window starts here (render thread)
};

}  // namespace mcla::gpu

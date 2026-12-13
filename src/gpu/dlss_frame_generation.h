#pragma once
// ===========================================================================
// MCLA GPU renderer -- NVIDIA DLSS frame generation
// ===========================================================================
// An interpolated frame between every two the game renders (2x), or two or three (3x, 4x on an
// RTX 50 series), made by NVIDIA's DLSS frame generation through Streamline's sl.dlss_g plugin. It
// is the NVIDIA counterpart of FSR frame generation (frame_generation.h) and is chosen in the same
// setting: mcla_gpu_frame_generation = off | fsr31 | dlss (live), with mcla_gpu_frame_generation_
// multiplier (2, 3 or 4) beside it where the card takes more than 2x. The two never run together.
// An RTX 40 or 50 series card (the plugin's own support query decides, never a list: on D3D12 and
// on Vulkan with Streamline hooked into the device, which is a start-time choice there like DLSS
// Super Resolution's), the files next to the game (the launcher's setup fetches them on a PC with an
// NVIDIA RTX card), hardware-accelerated GPU scheduling on in Windows.
//
// What is different from FSR's: Streamline owns the swap chain and the pacing.
//  - The swap chain is Streamline's proxy chain while frame generation runs: the frame generation
//    plugin is loaded (temporal_dlss.h dlss::LoadFrameGeneration), the chain made again through the
//    plugin's proxy of the DXGI factory (D3D12: SwapChain::SetFactoryWrapper; Vulkan: the chain is
//    made through the interposer's functions, whose plugin hooks are then in), and Present is
//    asynchronous on the plugin's pacer. Switched off, the chain is made again, plain, after the plugin
//    is unloaded, so nothing pays for the proxy (the guide's section 18). FSR's pacer thread and its
//    second queue are not used: the real frame is presented as ever on the render queue.
//  - Reflex through Streamline is required and is made the latency reducer while it runs
//    (latency.h UseStreamline): the PC latency markers carry the frame index the constants and tags
//    have, the id of the frame the host render thread is presenting (latency::RenderFrameId); a frame
//    that has none is not generated.
//  - Inputs, per generated frame (dlss::TagFrameGeneration, valid until the present): the constants
//    from the temporal system's camera (the same as Super Resolution's), the depth and motion vectors it
//    keeps (the render size), the HUD-less colour and the UI buffer at the back buffer's size. The
//    HUD-less colour is the present pass run a second time over the frame layers' hudless image
//    (or HDR stage 3's float scene), so it has the back buffer's own colour space and post-processing
//    (the game's gamma table, FSR1, the HDR10 output step); the UI buffer is the frame layers' UI
//    fitted the same way (dlssg_ui_ps.hlsl: premultiplied colour and coverage, nothing where there is
//    no UI). At a render scale above 1 both read the layers' first host column and row (FrameLayers::
//    Frame::gap) from the next ones, as the HDR compose and frame generation do: the game never wrote
//    them. The ImGui overlay is drawn into the back buffer only, so it is interpolated with the
//    picture: occasional, accepted.
//  - It is off (slDLSSGSetOptions mode off, nothing tagged, the plugin keeps its memory) in every frame
//    that is not a rendered game scene: the pause menu, the map, menus, loading and movies (no anchor,
//    no vectors, frame layers not valid), an idle present, a frame with no latency id or before Reflex
//    runs, the HDR debug views, a back buffer under the plugin's smallest size. Around a resize, a
//    fullscreen change or any other remake of the swap chain it is switched off altogether (the chain
//    made plain, frame generation on again 0.6 s after the last change): the guide forbids window
//    operations while it is on.
//  - It never runs without the temporal system's vectors and the frame layers: both are asked for
//    while the setting is on (RequestVectorsForDlssFrameGeneration, FrameLayers::
//    kRequesterDlssFrameGeneration), with or without an upscaler (with DLSS Super Resolution the two
//    share the frame token and the camera; Super Resolution's frame index is the latency id while the
//    proxy chain is in use).
//
// The frame (Renderer::RecordPresentPass, render thread): after the real frame's present pass, Record
// makes the HUD-less image and the UI image, leaves the four tagged images (depth, vectors, HUD-less,
// UI) in the compute read state (D3D12 NON_PIXEL_SHADER_RESOURCE, Vulkan SHADER_READ_ONLY_OPTIMAL: what
// the tags say), sets the options when they changed and the constants and tags; the renderer then
// submits and presents, with the latency reducer's present markers around Present as always.
//
// The frame cap counts rendered frames, as FSR's does (mcla_gpu_frame_generation_fps_limit; HALF
// DISPLAY is the display's rate over the multiplier). Vertical sync is the player's own where the
// plugin says it supports it (D3D12), else off.
//
// Threading: the render thread for everything; Initialize and Shutdown on the lifecycle thread.
//
// The module compiles as a stub when the Streamline SDK has no frame generation headers (LARECOMP_HAS_DLSS_G).
//
// D3D12 creates the swap chain through Streamline's proxy factory and supplies the native command queue.
//
// Frame tagging waits for Reflex to start. Streamline reports the number of presented frames through DLSSGState.
//
// SwapChain::MakeChain uses the buffer count as the proxy chain's frame latency to leave room for generated presents.
//
// NativeImageOf uses kComputeRead for tagged images. The tags remain valid through the present.
//
// The HUD-less colour and UI images are tagged separately. UI recomposition is disabled.
//
// HDR10 requires an R10G10B10A2 proxy chain. Switching HDR recreates the swap chain and sends the metadata again.
//
// Vulkan uses Streamline's swap chain hooks and the graphics, compute and optical flow queues requested by the plugin.
//
// The Vulkan device must be opened through Streamline. Enabling frame generation on a plain device requires a restart.
//
// Shutdown releases the proxy swap chain before shutting down Streamline.
//
// VulkanInstanceProcAddr is read at frame boundaries. Its atomic cache lets rendering continue while Streamline creates the DLSS feature.
//
// The switch-off path disables generation, lets the proxy chain present through the wind-down, and then unloads the plugin.
//
// DriverStillPaces compares the driver's pacing with the state before frame generation. The wind-down is bounded by kWindDownMax.
//
// RearmDriver restores the device's Reflex path after the plain swap chain is active.
//
//    The driver sleep-status query reads the multiplier and dynamic-control fields from
//    NV_GET_SLEEP_STATUS_PARAMS_V1. A zero multiplier leaves the interval check as the remaining signal.
//
// ===========================================================================

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include <plume_render_interface.h>

#include "frame_generation_switch.h"
#include "host_passes.h"
#include "latency.h"
#include "output_policy.h"
#include "textures.h"

namespace mcla::gpu {

class Device;
class FrameLayers;
class FrameRing;
class PassTiming;
class PresentPass;
class SwapChain;
class TemporalSystem;

class DlssFrameGeneration {
 public:
  // The generated frames a rendered one gets at most (the multiplier row's top): 2x, 3x, 4x.
  static constexpr uint32_t kMaxMultiplier = 4;
  // Guest frames in a row with nothing generated before the window-size images are released.
  static constexpr uint32_t kReleaseAfterFrames = 1200;
  // After a resize or any other remake of the swap chain, frame generation waits this long for the
  // window to settle before it is switched on again.
  static constexpr std::chrono::milliseconds kSettle{600};
  // Switching off from the setting: the plugin is first told to stop generating and given this many
  // presents to act on it (it tidies its pacing and flip state in its present, not in the options
  // call), at most kWindDownMax, before the swap chain is made plain and the plugin unloaded.
  // A switch off for a window change (Renderer::RebuildSwapChain) is not wound down: the chain has to
  // change at once.
  // CHECK: whether a pace that outlasts the plugin shows after such a switch too (the "5 s after
  // switching off" line is not logged for it); if so the wind-down needs to run before the rebuild.
  static constexpr uint32_t kWindDownFrames = 3;
  static constexpr std::chrono::milliseconds kWindDownMax{3000};
  // Told off, the plugin takes apart its pacing and flip metering over more than three presents (it
  // set them up over about 0.4 s, on a thread of its own, when it was switched on): the switch waits
  // at least this long, and until the driver's account of the pacing (latency.h DriverPacing) no longer
  // shows frame generation's, up to kWindDownMax.
  static constexpr std::chrono::milliseconds kWindDownMin{800};

  DlssFrameGeneration();
  ~DlssFrameGeneration();
  DlssFrameGeneration(const DlssFrameGeneration&) = delete;
  DlssFrameGeneration& operator=(const DlssFrameGeneration&) = delete;

  // After the swap chain, the passes, the present pass, the frame layers and the temporal system
  // exist (the lifecycle thread, before the render thread starts). Never fails the renderer; the
  // setting is simply not offered where nothing can run.
  void Initialize(Device& device, FrameRing& frames, HostPasses& passes, PassTiming& pass_timing,
                  FrameLayers& layers, TemporalSystem& temporal, PresentPass& present,
                  SwapChain& swap_chain);
  // GPU idle, before the temporal system and Streamline shut down: frame generation off, the proxy
  // swap chain destroyed (a Streamline plugin must not outlive the chain it owns), the plugin unloaded.
  void Shutdown(SwapChain& swap_chain);

  // ---- the setting, at a frame boundary (no list open) --------------------------------------
  using Change = FrameGenerationChange;
  // Reads the setting and what Streamline says, publishes both (the menu reads them), asks the
  // temporal system for the vectors and the frame layers for their layers while the setting is on
  // and the plugin can run, and says which way the renderer should switch the swap chain.
  Change Poll();
  // kOn, before the swap chain is made again: the plugin is loaded (a pause: it starts its network)
  // and the swap chain is told to be Streamline's. kWait: Streamline is busy with a feature, ask again
  // at the next frame; kFailed: frame generation is off for the session (logged).
  enum class Prepared : uint8_t { kReady, kWait, kFailed };
  Prepared PrepareSwitchOn();
  // kOff, between the old swap chain's destruction and the plain one's creation: the plugin is
  // unloaded (the chain made after is not its proxy).
  void BeforePlainChain();
  // After the swap chain was made again (`ok`: a chain exists on the queue asked for): kOn starts
  // generating (the first frames are real ones until the latency reducer is Streamline's and has
  // made its sleeps), kOff releases what frame generation held; a failure leaves it off for the
  // session. `resize`: the switch off was made for a window change, and frame generation comes back
  // by itself once the window has been still for kSettle.
  void CompleteSwitch(Change change, bool ok, bool resize);
  // The swap chain was made again for another reason (an HDR switch): the window-size images follow
  // the new format and size (made again at the next frame).
  void OnSwapChainChanged();
  // True while the plugin is being taken off generation before the switch off (Poll).
  bool winding_down() const { return winding_down_; }
  // Vertical sync: the player's own where the plugin supports it, else off.
  bool WantsVsync() const;

  // True while frame generation runs: the swap chain is Streamline's proxy chain and the frame is
  // recorded through Record.
  bool active() const { return active_; }

  // ---- per frame, on the render thread -----------------------------------------------------
  // What Record needs of the present about to be recorded (as FrameGeneration::GenerateArgs).
  struct FrameArgs {
    bool guest_frame = false;      // a guest present (not an idle one)
    TextureKey front;              // the front buffer's key (PresentPass::front_key)
    uint32_t front_width = 0;      // ... and the size the present reads of it, host pixels
    uint32_t front_height = 0;
    uint32_t window_width = 0;     // the swap chain's size
    uint32_t window_height = 0;
    uint32_t back_buffers = 0;     // its image count
    bool hdr = false;              // native HDR content
    const HostImage* sdr_transport_image = nullptr;  // reusable BGRA8 target for the hudless pass
    PresentOutput sdr_transport_output = PresentOutput::kSdr;
    float sdr_transport_white = 0.0f;
  };
  // Outside a render pass, after the real frame's present pass was recorded (the present pass holds
  // nothing for the frame after it): when this frame can be generated, makes the HUD-less image and the
  // UI image, leaves the four tagged images in the compute read state and tags them with the frame's
  // constants, and tells Streamline to generate; otherwise tells it not to. Returns whether this frame
  // is generated.
  bool Record(plume::RenderCommandList* list, const FrameArgs& args);
  // After the frame was presented: the plugin's state is read now and then; a failure it names
  // switches frame generation off (Poll).
  void AfterPresent(uint64_t card_session, int64_t present_at);

  // Video memory frame generation holds now (the two window-size images; the plugin's own memory
  // is Streamline's and is reported by the plugin's state when asked).
  uint64_t HeldBytes() const;
  std::string TakeSummary();

 private:
  struct Options {
    bool on = false;
    uint32_t frames = 0;
    uint32_t back[2] = {};
    uint32_t render[2] = {};
    uint32_t buffers = 0;
    bool operator==(const Options& o) const {
      return on == o.on && frames == o.frames && back[0] == o.back[0] && back[1] == o.back[1] &&
             render[0] == o.render[0] && render[1] == o.render[1] && buffers == o.buffers;
    }
  };

  bool SettingIsDlss() const;
  bool Candidate() const;       // this PC may run it: an NVIDIA RTX 40 or 50 by name, the files there
  void Publish();
  void ReadDisplayRefresh();
  uint32_t Multiplier() const;  // the setting clamped to what the plugin says
  bool MakePasses(bool hdr);
  bool EnsureImages(uint32_t width, uint32_t height, plume::RenderFormat format);
  void ReleaseImages(const char* why);
  // Tells the plugin to generate (`on`) or not, when that changed; false when it could not be told
  // (Streamline busy making a feature: the frame goes without it).
  bool ApplyOptions(bool on, const FrameArgs& args, uint32_t render_w, uint32_t render_h);
  bool NotGenerated(uint64_t& counter, const FrameArgs& args);
  // Poll, with frame generation running and the setting off (or the plugin unable to run): true when
  // the plugin has been told off and has presented since, so the swap chain can be made plain.
  bool WoundDown();
  // Record, while winding down: the plugin is told off and the presents after that are counted.
  bool WindDownFrame(const FrameArgs& args);
  // Poll, after a switch off: says once what the game's frame rate is five seconds later and which
  // frame caps are in effect, so a pace that outlasts frame generation is told from a cap of ours; and
  // how long the driver's Reflex wait takes of a frame and what the driver says its pacing is.
  void ProbeAfterOff();
  // The driver's account of the pacing, in the log (`when`: where in the switch it is read), and
  // whether it still shows frame generation's (a multiplier above 1, or an interval over the one the
  // driver had before frame generation first ran).
  void LogPacing(const std::string& when);
  bool DriverStillPaces() const;
  void Fail(const std::string& why);
  void NoteState();

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  HostPasses* passes_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  FrameLayers* layers_ = nullptr;
  TemporalSystem* temporal_ = nullptr;
  PresentPass* present_ = nullptr;
  SwapChain* swap_chain_ = nullptr;
  bool initialized_ = false;
  bool vulkan_ = false;
  std::string gpu_name_;
  uint32_t vendor_ = 0;
  bool files_ok_ = false;         // the frame generation files are next to the exe
  std::string files_missing_;
  uint32_t min_size_ = 0;         // the plugin's smallest back buffer width or height (0: not known)
  uint64_t last_frame_ = ~uint64_t(0);  // the guest frame of the last one generated

  // The setting's state (render thread).
  bool active_ = false;
  bool failed_ = false;           // it could not be switched on, or failed: off for the session
  bool wanted_ = false;           // the last read: chosen, supported, nothing in the way
  bool plugin_loaded_ = false;    // PrepareSwitchOn loaded it and BeforePlainChain has not unloaded it
  bool unload_pending_ = false;   // the plugin could not be unloaded at the switch off: tried again
  bool winding_down_ = false;     // the setting went off: the plugin is told off before the switch
  bool release_told_ = false;     // ... and told to release everything it holds (once)
  std::chrono::steady_clock::time_point wind_began_{};
  uint32_t wind_frames_ = 0;      // presents since the plugin was told off, while winding down
  bool wind_timeout_logged_ = false;
  std::chrono::steady_clock::time_point off_at_{};  // when the last switch off completed
  uint64_t off_polls_ = 0;        // frame boundaries since then (about one a guest frame)
  bool probe_pending_ = false;
  // The driver's pacing as it was before frame generation first ran, to compare with afterwards.
  latency::DriverPacing pacing_before_{};
  bool pacing_before_ok_ = false;
  bool logged_unavailable_ = false;
  std::chrono::steady_clock::time_point settle_until_{};
  uint32_t refresh_hz_ = 0;
  std::chrono::steady_clock::time_point refresh_read_{};

  // What Streamline has (render thread): the last options told, and the count of frames since it
  // was told on (the first is a reset).
  Options applied_;
  bool options_known_ = false;
  uint32_t frames_on_ = 0;
  uint32_t status_failures_ = 0;
  uint32_t frames_since_state_ = 0;
  uint64_t card_session_ = 0;
  int64_t card_state_at_ = 0;
  uint32_t idle_guest_frames_ = 0;

  // The passes and the two window-size images (made on the first switch on).
  std::unique_ptr<plume::RenderShader> ui_shader_;
  std::unique_ptr<plume::RenderPipeline> ui_pipeline_;
  bool ui_hdr_ = false;
  HostImage hudless_;  // the swap chain's format: the picture without the UI, as the back buffer has it
  HostImage ui_;       // R8G8B8A8_UNORM: the UI, premultiplied colour and coverage, back buffer terms

  struct Stats {
    uint64_t presents = 0;
    uint64_t generated = 0;
    uint64_t not_idle = 0;          // an idle present
    uint64_t not_unmarked = 0;      // Reflex runs, and the frame had no latency id (not a game frame)
    uint64_t not_reflex = 0;        // Reflex through Streamline was not running yet (no frame has
                                    // markers before: the first seconds, or while it waits for Streamline)
    uint64_t not_scene = 0;         // no anchor or no vectors: not a rendered game scene
    uint64_t not_layers = 0;        // the frame layers were not the picture's, or not valid
    uint64_t not_busy = 0;          // Streamline was making a feature
    uint64_t not_small = 0;         // the back buffer is under the plugin's smallest size
    uint64_t not_failed = 0;        // a call failed
    uint64_t not_winding = 0;       // the setting went off: being taken off generation
    uint64_t option_changes = 0;
  };
  Stats stats_;
};

}  // namespace mcla::gpu

#pragma once
// ===========================================================================
// MCLA GPU renderer (Plume) -- what the app and the guest hooks call
// ===========================================================================
// src/gpu/ is the renderer the project is moving to: Plume over D3D12 today,
// Vulkan from the same code, one backend per build.
//
// The mode is the SDK's gpu.driver = larecomp (rexglue 0.11; before it, mcla_gpu with
// mcla_native_gfx_nocp, which are not settings any more). It owns the window's presentation, so it
// excludes the SDK's own Xenia GPU (the XENIA renderer: gpu.driver any / d3d12 / vulkan) and the
// legacy D3D12 runtime (mcla_native_gfx), and it runs with no emulated GPU in the process.
// Enabled() is the one test of which renderer runs; every caller asks it, none reads the settings.
//
// Every guest event that produces GPU work is captured with the device
// state it consumed and carried to the render thread in a byte stream (draws,
// clears, resolves, tiled rendering, the present), shader identities are exact,
// constants travel as versioned 64-byte blocks, and the render thread decodes
// and validates it against the shader pack, the guest shader layout and the
// format tables.
//
// The render thread draws the geometry, manages EDRAM clears and tiling, and
// presents the guest's front buffer through the display gamma table. The
// resolve bridge handles guest memory write-back and reads in other formats.
//
// Call order (all on the UI thread except where noted):
//   SetShaderPackFolder   from LarecompApp::OnInit, before Startup (optional)
//   SetShaderPackGate     from LarecompApp::OnInit, before Startup (optional)
//   Startup               from LarecompApp::OnInit, before LaunchTitle (the first-launch dialogs are drawn by it)
//   AttachShaderPacks     once the shader packs are built, when ShaderPacksAttached() is false
//   BeforeGuest*/AfterGuest*, OnGuestFrameEnd, OnGuestSwap
//                         guest threads, from src/native_gfx/hooks.cpp
//   RequestResize         window pixel-size changes
//   RequestTexture*       the pause menu's TEXTURE MODS rows (any thread)
//   PreviewRenderScale, GetRenderScaleStatus
//                         the pause menu's RENDER RES and FSR1 rows (any thread)
//   HdrOutputActive, HdrAuto*   the pause menu's HDR rows (any thread)
//   Shutdown              LarecompApp::OnStop: before the title is unloaded, with the UI loop still served
// ===========================================================================

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "city_pack_state.h"
#include "fg_xess_status.h"
#include "render_scale.h"

namespace rex {
struct NativeWindow;
}  // namespace rex
namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace mcla::gpu {

// gpu.driver names LARecomp's renderer and every prerequisite holds; false under the XENIA renderer.
// Valid from LarecompApp::OnInit on (before the settings exist it answers false without deciding).
// Decided on the first call and fixed for the process (gpu.driver is startup-only).
bool Enabled();

// Creates the device, the swap chain on `window` (IUISystem::GetNativeWindow), the renderer's
// components and the render thread, and connects the UI system: the renderer asks it for an overlay
// frame (IUISystem::DrawOverlays, overlay.h) once per presented frame. False when any of it fails;
// the reason is logged and the app should not start.
bool Startup(rex::ui::IUISystem& ui, const rex::NativeWindow& window);

// After Startup returned false: whether the player took the failure box's offer to start with the compatibility renderer (the XENIA renderer,
// the hidden fallback: renderer_fallback.h). The box has told the player already; the app writes gpu.driver and starts the game again.
bool StartupChoseCompatibilityRenderer();
// Before Startup, for the one try after an update (renderer_retry.h): a refusal shows no box and counts as the offer taken.
void RefuseWithoutAsking();
// The graphics device was lost since the start: nothing more is presented.
bool DeviceWasLost();

// The hotkeys the renderer answers (LarecompApp::StartOverlays binds them: ui.bind.gpu_*). Any thread;
// no-ops while the renderer is not running.
void RequestRenderDocCapture();  // the next frame, with RenderDoc (F11)
void RequestFrameTrace();        // a raw trace of the next guest frame (F10)
void RequestTextureDump();       // every texture of the next frame to the dump folder (F2)

// --- the shader packs (shaders.h) ---------------------------------------------
// The renderer starts without the shader packs when there are none yet: on a first run they are
// built from the player's game files, which exist only after the ISO wizard, and the wizard is
// drawn by this renderer. A pack that is in place when Startup runs is attached by Startup, as
// always. Without one the renderer is pending: guest draws find no shaders and are skipped
// (counted; nothing draws guest content). Once a build finished, AttachShaderPacks makes the
// renderer usable, before the guest is launched.

// UI thread, before Startup (LarecompApp::OnConfigurePaths): the folder the packs are looked for
// in first and built into. Not called: <exe>/cache/shaders, else the local application data
// folder. The cvar shader_pack_dir replaces both and then is the only folder. A pack that an
// older install left in <exe>/assets is still read when the folder has none.
void SetShaderPackFolder(const std::filesystem::path& folder);
// UI thread, before Startup: lets the app decide whether Startup attaches the packs that are in
// place. Startup asks once, after the device exists; false leaves the renderer pending. The app
// does that for packs its stamp says are stale: they are rebuilt, and a pack the renderer has
// mapped could not be replaced. Not set: whatever pack is valid is attached, as before.
void SetShaderPackGate(std::function<bool()> gate);
// Where a build of the packs should write: shader_pack_dir, else the folder from
// SetShaderPackFolder, else the default (made, and tried with a real file). Any thread.
std::filesystem::path ShaderPackFolder();
// The folders the renderer looks for a pack in when it starts, in order (ShaderStore::SearchFolders
// of the folder SetShaderPackFolder gave). The first with a valid pack is the one the game uses.
// Any thread; needs no renderer (the pipeline prebuild, pipeline_prebuild.h, reads it).
std::vector<std::filesystem::path> ShaderPackSearchFolders();
// True once the main pack is attached (at Startup or by AttachShaderPacks); false with no
// renderer. Any thread. A build is needed when this is false after Startup.
bool ShaderPacksAttached();
// UI thread, after Startup and a finished build, before the guest runs: attaches the packs in
// `folder` (empty: ShaderPackFolder()) and starts the pipeline cache and precache against them.
// True when attached (also when they were already). False, logged, when the pack is missing or
// invalid there: the renderer stays pending.
bool AttachShaderPacks(const std::filesystem::path& folder);

// --- guest capture (hooks.cpp) ------------------------------------------------
// Each hooked D3D call is bracketed: Before* runs before the original (it reads
// what the original consumes and clears -- the constant dirty masks, the state a
// clear or resolve reads), After* after it (the state the original set up). The
// token carries what Before* saw; an inactive token makes After* a no-op, so a
// call bracketed across startup or shutdown is simply not captured.

struct GuestCallToken {
  uint64_t vs_dirty = 0;  // D3DDevice +0 before the call
  uint64_t ps_dirty = 0;  // +8
  uint32_t snapshot = 0;  // event pre-state slot (1-based), 0 = none
  bool active = false;
};

enum class GuestEvent : uint8_t { kClear, kResolve, kTilingBegin, kTilingEnd };

// D3DDevice_DrawIndexedVertices / DrawVertices / BeginVertices.
GuestCallToken BeforeGuestDraw(const uint8_t* base, uint32_t device);
void AfterGuestDrawIndexed(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                           uint32_t primitive, int32_t base_vertex, uint32_t start_index,
                           uint32_t count);
void AfterGuestDrawVertices(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                            uint32_t primitive, uint32_t start_vertex, uint32_t count);
// `buffer` is BeginVertices' return value: where the caller writes the vertices.
void AfterGuestBeginVertices(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                             uint32_t primitive, uint32_t count, uint32_t stride,
                             uint32_t buffer);
void AfterGuestEndVertices(const uint8_t* base, uint32_t device);

// ClearF, Resolve, BeginTiling, EndTiling. `stack_pointer` is the caller's r1
// (Resolve reads ClearStencil and pParameters from the stack); 0 elsewhere.
GuestCallToken BeforeGuestEvent(const uint8_t* base, uint32_t device, GuestEvent event,
                                uint32_t stack_pointer);
// `caller` is the return address (LR) the hook was entered with.
void AfterGuestClear(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                     uint32_t caller, uint32_t flags, uint32_t rect, uint32_t color, float z,
                     uint32_t stencil);
void AfterGuestResolve(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                       uint32_t caller, uint32_t flags, uint32_t source_rect,
                       uint32_t dest_texture, uint32_t dest_point, uint32_t dest_level,
                       uint32_t dest_slice, uint32_t clear_color, float clear_z);
void AfterGuestBeginTiling(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                           uint32_t caller, uint32_t flags, uint32_t tile_count, uint32_t rects,
                           uint32_t clear_color, float clear_z, uint32_t clear_stencil);
void AfterGuestEndTiling(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                         uint32_t caller, uint32_t flags, uint32_t rects, uint32_t dest_texture,
                         uint32_t clear_color, float clear_z, uint32_t clear_stencil,
                         uint32_t params);

// rage::grcDevice::EndFrame, after the original. Keeps the game off its
// command-buffer cache: without a replay of our own, every draw has
// to reach the hooks. Applies whenever the mode is enabled.
void OnGuestFrameEnd(uint8_t* base);

// Guest render thread, D3DDevice_Swap, after the original (`device` and
// `front_buffer` are its r3/r4, read before it). Queues the present behind the
// frame's records and waits until the render thread ran it. No-op unless
// Startup succeeded and Shutdown has not begun.
void OnGuestSwap(const uint8_t* base, uint32_t device, uint32_t front_buffer);

// --- when frames reach the screen (diagnostics) ----------------------------
// After every present of a guest frame, on the render thread: the guest frame's
// ordinal among the guest presents (1 = the first) and what the presentation
// reports about its presents -- D3D12: DXGI's GetLastPresentCount after the
// present, and its frame statistics (the newest present on screen and the QPC
// time of the refresh it went out on); zeros on Vulkan. For mc_engine's
// cam_trace. nullptr, the default, is off: a present then costs one load.
struct PresentObservation {
  uint64_t guest_present = 0;
  uint64_t update_seq = 0;
  uint32_t present_count = 0;      // GetLastPresentCount
  bool statistics = false;         // the four below are valid
  uint32_t on_screen_present = 0;  // DXGI_FRAME_STATISTICS::PresentCount
  uint32_t present_refresh = 0;    // ::PresentRefreshCount
  uint32_t sync_refresh = 0;       // ::SyncRefreshCount
  int64_t sync_qpc = 0;            // ::SyncQPCTime
  int64_t target_qpc = 0;          // SetNextPresentTarget's time for this frame, 0 = none
  int64_t due_qpc = 0;             // the time it was held to (its target plus carried lateness), 0 = none
  int64_t ready_qpc = 0;           // when it was submitted, before the hold
};
using PresentObserver = void (*)(const PresentObservation& observation);
// Any thread.
void SetPresentObserver(PresentObserver observer);

// --- scheduled presents (present_schedule.h) ---------------------------------
// Keep the mark and its positive QPC timestamp in one atomic hand-over. SkippedRefresh: the
// frame is not held back by the lateness of the frames before it (the plan moved past a miss,
// or every frame has whole refreshes: frame_pacing_rules.h DropsCarry).
class PresentTarget {
 public:
  constexpr PresentTarget(int64_t qpc = 0, bool skipped_refresh = false)
      : value_(skipped_refresh ? -qpc : qpc) {}
  constexpr int64_t Qpc() const { return value_ < 0 ? -value_ : value_; }
  constexpr bool SkippedRefresh() const { return value_ < 0; }

 private:
  int64_t value_;
};

// The frame pacer (mc_engine/hooks/frame_pacing.cpp) has each guest frame reach
// the screen at a time it chose: QPC ticks. Guest render thread, inside
// D3DDevice_Swap before OnGuestSwap: the present OnGuestSwap queues carries
// `qpc`, and the render thread holds the swap chain's present until then (after
// the frame's GPU work is submitted and the guest released). 0 = when ready.
void SetNextPresentTarget(PresentTarget target);
void SetNextPresentUpdate(uint64_t seq);
// Capture mode: the same mailbox for a tag the present record carries to the render thread
// (mc_engine/cinematic/capture_mode.h: the update the frame shows, and whether it is a frame of the capture take; the hand-over of the
// frame stamped it). Guest render thread, inside D3DDevice_Swap before OnGuestSwap. 0 = none.
void SetNextPresentTag(uint64_t tag);
// Whether the renderer can hold guest presents to their targets, including
// presentation availability and frame generation ownership. Any thread.
bool SchedulesPresents();
// Apply the Windows NVIDIA Vulkan present ceiling to an existing rendered-frame limit. Any thread.
int32_t LimitFrameRateForComposedPresents(int32_t limit);
// What scheduled frames came to, oldest first, since the last call: per frame,
// its target and how its readiness compared with it (ready minus target, QPC
// ticks; negative when it was held), and -- with `on_screen`, D3D12 frame
// statistics -- how much later than the target it reached the screen beyond
// the learned flip delay. At most `capacity`; the rest waits for the next call.
// One consumer thread.
struct PresentReport {
  int64_t target = 0;
  int64_t late = 0;
  bool on_screen = false;
  // On screen only: the target the frame was planned for, and how much later than
  // that it got there. `target` above is when it was to be shown after any wait
  // the schedule or the GPU had added.
  int64_t planned = 0;
  int64_t behind = 0;
};
uint32_t TakePresentReports(PresentReport* out, uint32_t capacity);

// --- guest GPU fences ------------------------------------------
// The render thread plays the guest's GPU: it holds the write of the guest's
// retired fence from Startup to Shutdown and publishes each fence when it has
// executed every record captured before it.

// sub_82411CD0, AFTER the original. `value` is the device's issued counter
// read before it -- what the inserted EVENT_WRITE carries. Becomes a fence
// record when the capture is on.
void OnGuestFenceInserted(uint32_t device, uint32_t value);
// True while the render thread writes the retired fence and the capture is on.
// D3DDevice_BlockUntilIdle then waits on a real fence.
bool RetiresGuestFences();
// sub_82425C18, the guest's "GPU is hung" detector, in this mode: logs and
// returns; the hook makes the guest keep waiting. Any guest thread.
void OnGuestGpuHangCheck(const uint8_t* base, uint32_t device);
// A D3DDevice_BlockOnFence call that found its fence pending, and how long it
// waited. Any guest thread.
void NoteGuestFenceWait(uint64_t wait_ns);

// --- CPU access to resolve destinations ---------------------

// D3DResource_Lock (sub_82421CA0), BEFORE the original: r3 the resource, r6
// the level, r9 the level's address (with its window), r10 its size. A range
// that holds the destination of a resolve the capture recorded becomes a lock
// record. Any guest thread.
void OnGuestLock(uint32_t resource, uint32_t level, uint32_t address, uint32_t size);

// --- the scene's composition ---------------------------------

// sub_8260EFD0 (the end of the post chain, inside the post object's bucket-28
// draw), AFTER the original: the scene's image is composed, nothing has copied
// it yet, and what the frame draws after it is screen-space. `bucket`: the
// bucket's bit. Becomes a composite record when the capture is on. Guest
// render thread. `tag` is the record's second word: 0 except for the rear view mirror's begin marker, which carries the phase's field (mirror_view_link.h PhaseField).
void OnGuestSceneComposited(uint32_t bucket, uint32_t tag = 0);

// --- the shared rear view (mirror_view.h) -----------------

// The guest's two hooks around the rear view mirror's render phase (0x1000000): `begin` at the phase's
// begin (the entry of sub_82308178, Patch_RearViewDiag), `!begin` after its end callback (0x822E6908,
// Patch_RearViewPhaseEnd, r30 = 0x1000000). Becomes a marker on the composite record's side channel
// (mirror_view_link.h IsMarker), in order with the draws. The begin bucket carries HUD stamp eligibility.
// An end is sent only for a begin that was. On a frame whose phase is held (the cadence) send
// the two back to back: the host then stamps the held picture. The begin carries the field the phase's camera was built with (mirror_view_link.h PhaseField, from the latest CameraFacts: the camera step runs
// just before the begin, on this thread). Publish the rectangle first
// (mirror_draws::Publish), also for a phase no HUD mirror asked for. Guest render thread.
void NoteMirrorPhase(bool begin, bool hud_stamp);

// What mcla_gpu_mirror_view alone used to say, now with the SIDE MIRRORS row under it (mirror_setting.h Resolve): 0 the game's own visible HUD mirror, 1 to 4 the shared view is
// on (1 at the card's class size, 2 to 4 at the Low, Mid or High size; the row gives 3 for HIGH and 4 for ULTRA). The guest half is on exactly while this is not 0 (rear_view.cpp SharedViewOn). Any thread, cheap.
int MirrorViewMode();

// --- occlusion queries (occlusion.h) --------------------------------------

// sub_824302F0 (D3DQuery::Issue's sample count event: `query` the D3DQuery object,
// `is_begin` its begin or end), BEFORE the original. Guest render thread.
void OnGuestOcclusionEvent(const uint8_t* base, uint32_t query, bool is_begin);
// sub_8241E088 (D3DQuery::GetData), BEFORE the original: a count the host has delivered
// for the query is written to its record first. Guest thread.
void OnGuestQueryGetData(const uint8_t* base, uint32_t query);

// The UI event and the SDK's present thread can both report the same window pixel-size change.
// The render thread checks the current size and mode at the next present.
enum class ResizeSource : uint8_t { kWindowEvent = 1, kSdkSurface = 2 };
void RequestResize(ResizeSource source);

// Any thread. Texture mods: every texture the renderer holds to the dump
// folder (F2 does only the next frame's), and the replacement folders read
// again (textures.h). Nothing when the Plume renderer is not running.
void RequestTextureDumpAll();
void RequestTextureReload();

// Any thread: the internal resolution scale these settings choose
// (render_scale.h) for the window as it is now -- the swap chain's
// last size; before the renderer is up, a window measured as the game's
// screen. The pause menu labels its RENDER RES and FSR1 rows with it.
RenderScaleChoice PreviewRenderScale(double asked, bool fsr, FsrPreset preset);
// Render thread (the temporal system, at every frame boundary): the scale the settings ask for now,
// the cvars read and the window as it is (the swap chain's last size; 0x0 in the choice's window
// fields until the renderer has published one). The renderer follows it while the game runs.
RenderScaleChoice WantedRenderScale();
// Any thread: the scale the renderer's images of the screen are made at now, and the one the settings
// ask for that could not be made for want of video memory (render_scale.h RenderScaleStatus). The
// pause menu's RENDER SCALE row says "LIMITED (NN%)" for it, NN being the share that runs.
RenderScaleStatus GetRenderScaleStatus();

// Any thread: the window's swap chain is HDR10 (hdr.h). False before the renderer is up and when
// HDR is off or could not be had; the pause menu greys its HDR level rows then.
bool HdrOutputActive();
// Any thread: what 0 (AUTO) stands for in the HDR level settings now, in nits: Windows' report for
// the display the window is on, else 200 and 1000.
float HdrAutoPaperWhiteNits();
float HdrAutoPeakNits();

// --- the HUD fade (ui_fade.h) ------------------------------------------------------------------
// The picture shows the 3D scene plus the game's UI layer times an alpha that the debug-only cvar
// mcla_cin_hud_alpha holds (mc_engine/cinematic/hud.h writes it for a scene). The renderer follows
// it at each frame boundary. All three are for any thread and need no renderer: before one is up,
// or with another renderer, they only store.
// The next change of the alpha takes `seconds` (0 or less, or NaN: at once) instead of being
// instant. Asked once, used once: by the first change the renderer sees afterwards.
void SetUiAlphaFade(float seconds);
// Keep the UI split ready at alpha 1 (the layers run and the present composes them, which costs
// about 0.4 ms at 3x), so that the first frame below 1 does not pay for making the layers' pipeline
// and images. Without it the layers start at the frame boundary where the alpha first drops.
void ArmUiLayer(bool armed);
// The alpha the present shows the game's UI at now, as the renderer last applied it (1: the game's
// own frame; also 1 while the layers cannot be made).
float UiAlpha();
// Hide the whole UI layer, in a pause view too and whatever mcla_cin_hud_alpha says, while a still
// without it is taken (hooks/photo_still.cpp). Any thread.
void HideUiForStill(bool hidden);

// UI thread, at app shutdown: stops the capture, disconnects the overlay passes,
// stops the render thread (with a deadline), drains the GPU and releases its objects,
// then hands the retired fence back to the vblank thread. With fast_exit and the
// opt-in setting, the process-lifetime renderer keeps its final GPU objects for OS cleanup.
// Returns true when the renderer and its workers were retained and the process must exit
// without running driver DLL finalizers. Safe to call more than once.
bool Shutdown(bool fast_exit = false);

// Where the renderer's Shutdown() is, for the close watchdog (larecomp_app.cpp, close_watchdog.h): any thread, no lock, never blocks.
// A close whose renderer is moving, or is inside the driver's own teardown call, is slow, not hung. `quiet_ms` counts from the
// last change of stage (or from the end of the shutdown); `stage` is static text naming the stage that is running now, null before
// the shutdown starts and after it ends.
struct ShutdownProgress {
  bool started = false;      // Renderer::Shutdown has begun (also true once it has ended)
  bool finished = false;     // ... and returned
  const char* stage = nullptr;
  bool driver_call = false;  // the stage is one call into the graphics driver, which returns by itself
  int64_t quiet_ms = 0;
};
ShutdownProgress ReadShutdownProgress();

// graphics_backend = "auto" as the Plume renderer decides it (ChooseAutoBackend in backend.h):
// true when that is Vulkan. For the emulated GPU's backend (larecomp_app.h), which follows the same
// setting; backend.h itself needs Plume's headers, this one doesn't.
// With `adapter` given, and Vulkan chosen, it receives the name of the GPU that choice was made for.
bool AutoBackendIsVulkan(const std::string& preferred_adapter, std::string* adapter = nullptr);

// The emulated GPU (Xenia) path, which has no say in which GPU it runs on: the SDK takes Direct3D 12's
// first adapter that is not software and Vulkan's first device, and on a PC with two GPUs that is often
// the weaker one, the one that drives the screen. This is the number to give the SDK's d3d12_adapter
// (`vulkan` false: the adapter in IDXGIFactory1's order) or vulkan_device (the device in the loader's
// order) so that it runs on the GPU the Plume renderer would use: `preferred_adapter` (mcla_gpu_adapter,
// or the GPU graphics_backend = auto chose Vulkan for) by name; else on D3D12 the adapter Windows'
// graphics setting for this exe names, else the high-performance GPU; else on Vulkan a discrete GPU
// before an integrated one. -1: no opinion, the SDK chooses (also on Linux for D3D12, which has none).
int XeniaAdapterIndex(bool vulkan, const std::string& preferred_adapter);

// MF: UI thread, between renderer Startup and Shutdown. Null without the native renderer.
class Device;
const Device* MachineFactsDevice();

// --- the temporal upscalers (temporal_backend.h) ---------------------------------------------------
// What the player's Upscaling rows need, in plain types (the rest of the app sees no Plume header).
// mcla_gpu_upscaler is off | fsr31 | fsr4 | dlss | xess; a choice this PC cannot run is treated as off (DLSS
// that can run only from the next start leaves the running path alone: `kept` below) and
// the menu does not list it (DLSS without its files is listed, greyed, as "needs setup").
enum class Upscaler : uint8_t { kOff, kFsr31, kFsr4, kDlss, kXeSS,
#if defined(__APPLE__)
  kMetalFx,
#endif
  kCount };
const char* UpscalerName(Upscaler upscaler);
#if defined(__APPLE__)
// Apply Auto after the existing player and frame-generation pacing policy.
int32_t MetalFxAutoFpsLimit(int32_t other_limit);
#endif

enum class XeSSSrReason : uint8_t { kNone, kFiles, kDevice, kDriver, kMemory, kVulkan, kFailed };
constexpr const char* XeSSSrReasonText(XeSSSrReason reason) {
  switch (reason) {
    case XeSSSrReason::kFiles: return "Run Setup to install the Intel XeSS files";
    case XeSSSrReason::kDevice: return "This graphics card does not support XeSS-SR";
    case XeSSSrReason::kDriver: return "Update the graphics driver";
    case XeSSSrReason::kMemory: return "Not enough video memory";
    case XeSSSrReason::kVulkan: return "Vulkan driver lacks a feature XeSS-SR needs";
    case XeSSSrReason::kFailed: return "Could not start XeSS-SR";
    default: return "";
  }
}

// The vendors' quality modes: their names and the render size as a share of the output. FSR 3.1
// and FSR 4 share one table (Native AA 100%, Quality 67%, Balanced 59%, Performance 50%, Ultra
// Performance 33%); DLSS's differs in the names (DLAA for the first) and in Balanced (58%).
enum class UpscaleMode : uint8_t { kNativeAa, kQuality, kBalanced, kPerformance, kUltraPerformance,
                                   kUltraQualityPlus, kUltraQuality, kCount };
inline constexpr uint32_t kFsrModeCount = uint32_t(UpscaleMode::kUltraPerformance) + 1;
inline constexpr uint32_t kDlssModeCount = uint32_t(UpscaleMode::kUltraPerformance) + 1;
struct ModeInfo {
  const char* cvar;   // saved mode word, e.g. native_aa (dlaa for DLSS) or quality
  const char* name;   // mode label, e.g. NATIVE AA (DLAA) or QUALITY
  uint32_t percent;  // render size as a percentage of the output, per axis
  double ratio;      // output size over render size, per axis (e.g. 1.5 for FSR Quality)
};
// `upscaler` picks the table (FSR's for off, FSR 3.1 and FSR 4).
const ModeInfo& ModeInfoOf(Upscaler upscaler, UpscaleMode mode);
inline const ModeInfo& ModeInfoOf(UpscaleMode mode) { return ModeInfoOf(Upscaler::kFsr31, mode); }

// Any thread. Written by the renderer's upscaler backends when their probes end (and when
// something fails) and by the temporal system as frames go.
struct UpscalerAvailability {
#if defined(__APPLE__)
  bool metalfx_probed = false;
  bool metalfx = false;
  uint32_t metalfx_modes = 0;
  UpscaleMode metalfx_auto_mode = UpscaleMode::kNativeAa;
  bool metalfx_auto_chosen = false;
  int32_t metalfx_auto_fps = 0;
#endif
  bool probed = false;  // the FidelityFX answers (fsr31, fsr4) are final
  bool fsr31 = false;   // can run on this PC: listed under Upscaling
  bool fsr4 = false;    // its provider really loads here
  // NVIDIA DLSS (through Streamline). Three states of a card that could run it: the files are
  // there and it can run (dlss); the files are missing or fail their signature check (needs setup:
  // listed greyed, the game runs); it can run, but only from the next start (Vulkan: the device is
  // made with Streamline's help, so the choice has to be there when the game starts).
  bool dlss_probed = false;         // the DLSS answers are final
  bool dlss = false;                // can run on this PC now: listed under Upscaling
  bool dlss_needs_setup = false;    // an NVIDIA RTX card, files missing: listed greyed
  bool dlss_after_restart = false;  // listed; runs from the next start
  bool xess_probe_enabled = false;
  bool xess_probed = false;
  bool xess_available = false;
  XeSSSrReason xess_reason = XeSSSrReason::kNone;
  uint32_t xess_modes_refused = 0;
  uint32_t xess_modes_pending = 0;
  bool xess_modes_known = false;
  // DLSS takes a render size of its own for each mode at an output size (Ultra Performance's is exact,
  // the others lie in a range), so a mode can be unable to run at the output the renderer works at:
  // Ultra Performance needs a scene of a third of the output, which is under the 0.5x the scene is
  // drawn at as its smallest for an output under 1.5x, and off the scale grid at 2560x1440. Bit i
  // set: UpscaleMode i cannot run there, as the DLSS runtime said (temporal_backend.h ModeVerdicts).
  // No bit while that is not known yet (the runtime has not started) or DLSS cannot run at all. The
  // pause menu's DLSS mode row says "(N/A)" for these, and a pick of one keeps the mode that runs.
  uint32_t dlss_modes_refused = 0;
  bool DlssModeRefused(UpscaleMode mode) const {
    static_assert(kDlssModeCount <= 32);
    return uint32_t(mode) < kDlssModeCount &&
           ((dlss_modes_refused >> uint32_t(mode)) & 1u) != 0;
  }
  bool CanRun(Upscaler upscaler) const {
    switch (upscaler) {
      case Upscaler::kFsr31: return fsr31;
      case Upscaler::kFsr4: return fsr4;
      case Upscaler::kDlss: return dlss;
      case Upscaler::kXeSS: return xess_probe_enabled && xess_probed && xess_available;
#if defined(__APPLE__)
      case Upscaler::kMetalFx: return metalfx_probed && metalfx;
#endif
      default: return false;
    }
  }
  bool ProbeEnded(Upscaler upscaler) const {
    switch (upscaler) {
      case Upscaler::kFsr31:
      case Upscaler::kFsr4: return probed;
      case Upscaler::kDlss: return dlss_probed;
      case Upscaler::kXeSS: return xess_probed;
#if defined(__APPLE__)
      case Upscaler::kMetalFx: return metalfx_probed;
#endif
      default: return false;
    }
  }
  Upscaler running = Upscaler::kOff;  // the one doing the work this moment
  // DLSS is chosen but this game can run it only from the next start (dlss_after_restart): the
  // upscaler the renderer keeps until then, with the mode it had (kOff: none runs, or nothing is
  // waiting). The pause menu shows that one as the active one, greyed, instead of the choice.
  Upscaler kept = Upscaler::kOff;
  // The settings ask for another upscaler or mode than the one running and its context is being made
  // (a live change, temporal.h): the old one goes on until it is ready.
  bool switching = false;
  // The upscaler the settings choose has no room in video memory: its context was not made because the use
  // plus what it needs would pass the line the caches start releasing at (vram_room.h), so the renderer runs
  // the next one down (FSR 4 -> FSR 3.1) or none, and asks again after a few seconds, less often each time.
  // Set from the first refusal until the choice is running or changes. The pause menu's UPSCALING row says
  // "(NO ROOM)", as frame generation's does (FrameGenerationAvailability::no_room).
  bool no_room = false;
};
UpscalerAvailability GetUpscalerAvailability();

// The upscalers' libraries load when they are first needed (upscaler_load_policy.h): FidelityFX's
// when an FSR is first asked for, NVIDIA's Streamline when DLSS is. The one thing that can be
// ready ahead of the player is DLSS's warm-up (Streamline's start and NGX's first features, about
// ten seconds of a worker thread), which begins once something says a live switch to DLSS may come:
// the player is at the UPSCALING or FRAME GENERATION row, or DLSS frame generation is chosen. Any thread, cheap
// after the first call; `why` is for the log, once. Nothing happens without an RTX card on D3D12.
void NoteUpscalerInterest(const char* why);
bool UpscalerInterestNoted();

// --- MSAA --------------------------------------------------------------------------------------
// The native renderer never turns the game's own MSAA switch off (hooks/graphics.cpp MsaaOff): the
// game always draws its 2 sample layout, and the host's MSAA level (EdramTargets::msaa_level: 1, 2,
// 4 or 8 samples on the images of the screen) is the player's choice, 1 for OFF and while an upscaler
// runs (an upscaler smooths the picture itself, and MSAA under it only costs time). The level
// changes while the game runs (msaa_level.h).
// The host MSAA level changes while the game runs (msaa_level.h): true from when a new level has
// stood still until its pipelines are made and the targets are made again. The pause menu's MSAA
// row says (APPLYING). Any thread.
bool MsaaSwitching();
// mcla_gpu_msaa_with_upscaler: the player's MSAA level stands while an upscaler runs (msaa_level.h).
bool MsaaKeptUnderUpscaler();

// --- the ray traced car self-reflection ----------------------------------------------------------
// True when this device can run it: Direct3D 12 with DXR 1.1 and shader model 6.5, or Vulkan with VK_KHR_ray_query
// (CarRtSupported in car_rt_scene.h), the car's structures set up and the pass's layout and shader made (car_rt_refl.h), and the ray
// tracing tier (rt_tier.h) above none (a card with no ray tracing units, and the Low class, trace nothing). False
// before the renderer has started and on a card or driver that cannot ray trace. The pause menu's
// CAR SELF-REFLECTIONS row lists RAY TRACED only where this is true. Any thread.
bool CarRtReflAvailable();

// --- the city pack and the ray traced city shadows -------------------------------------
// The ray traced sun shadows read the city pack (the city's geometry, built from the player's own game files: city_pack_state.h says how it comes to be there). The app tells the
// renderer how the pack stands; the renderer never reads the game files or the stamp. UI thread, before Startup (LarecompApp::SetupPresentation, with the shader pack gate); the
// hooks are called on the render thread.
struct CityPackHooks {
  // Which state the pack in CityPackFolder() is in for the player's game files (a few file stats, nothing hashed or decoded). `why` (may be null) gets the reason it is not current.
  std::function<city_rt::PackState(std::string* why)> state;
  // The renderer wants the pack and it is missing or stale: called once per session; the app builds it on a thread of its own and `state` answers "being built" from then on.
  std::function<void()> request_build;
  // The same two for the HIT DATA (the hit file and the texture file beside the pack, built over it): `hit_state` says which state they are in for the player's game files
  // (stat only), `request_hit_build` is called once per session when they are missing or stale and the renderer wants them (a consumer of the hit data is on, the pack is open). The app builds
  // them on a thread of its own, in the background, and `hit_state` answers "being built" until it ends. Null: the files are opened as they are.
  std::function<city_rt::PackState(std::string* why)> hit_state;
  std::function<void()> request_hit_build;
};
void SetCityPackHooks(CityPackHooks hooks);
// Where the city pack and its stamp are: <ShaderPackFolder()>/city. Any thread; needs no renderer (the launcher's setup, --build_city_pack, builds there).
std::filesystem::path CityPackFolder();
// True when this device can ray trace the city's sun shadows: the same device test as the car's ray traced effects (CarRtSupported: Direct3D 12 with DXR 1.1 and shader model 6.5, or
// Vulkan with VK_KHR_ray_query) and the pass's layout and shader made. False before the renderer has started and on a card or driver that cannot. The pause menu's RT SHADOWS
// row is grey with "(NO RT)" where this is false, and its AUTO says OFF there. Any thread.
bool CityRtShadowsAvailable();

// --- the ray traced bounce light (gi_setting.h) ---------------------------------------
// True once the probe field's update is built into this renderer: until then the RT BOUNCE LIGHT row is grey with "(NOT READY)", its AUTO says OFF and the field is never made.
// Any thread.
bool RtGiUpdateBuilt();
// True while the probe field stands in the picture and the screen-space bounce light is not built (the field's fade is 1): the pause menu's BOUNCE LIGHT row says "(REPLACED)". Set once a frame
// by the render thread, false before the renderer has started and while no field runs. Any thread.
bool RtGiReplacesBounceLight();
bool RtGiResourcePressure();

// --- the upscaler as the start found it (the size of the 3D scene) -------------------------------
// The scene is drawn smaller than the output only while an upscaler can make it whole again. The
// scene's first targets are made for the choice read once at the start: the upscaler and mode
// chosen, and whether this PC can run that upscaler (known when the upscaler probe has ended).
// `ratio` is the mode's output over render, per axis (1 when no upscaler runs); the renderer turns
// the startup decision into the scene's scale (upscale_sizes.h). The host's MSAA level is decided from
// it too (EdramTargets::DecideScene: 1 when `runs`). A change of upscaler or mode afterwards is made
// live by the temporal system at a frame boundary (temporal.h, "Changing the path"), and the MSAA
// level follows it (msaa_level.h).
struct StartUpscale {
  bool decided = false;
  bool probed = false;  // the upscaler probe had ended when it was decided
  Upscaler upscaler = Upscaler::kOff;  // as chosen
  bool runs = false;                   // chosen, and this PC can run it
  UpscaleMode mode = UpscaleMode::kNativeAa;  // as chosen, even if unavailable
  double ratio = 1.0;  // the mode's, when `runs`; else 1
};
// Decides on the first call (any thread; waits a few seconds for the probe when an upscaler is
// chosen), the same answer ever after. The game's own thread calls it first, when it makes its
// renderer (hooks/graphics.cpp MsaaOff), so the wait for the probe is not the renderer's.
StartUpscale GetStartUpscale();
// What has been decided so far, never waiting: `decided` is false before.
StartUpscale PeekStartUpscale();

// --- frame generation (frame_generation.h) -----------------------------------------------------------
// AMD's FSR 3.1 frame generation, mcla_gpu_frame_generation = off | fsr31 (live). Any thread.
struct FrameGenerationAvailability {
  bool probed = false;     // the runtime's answer is final
  bool available = false;  // FSR 3.1 frame generation can run on this PC: the pause menu lists the row
  bool failed = false;     // it was turned off for the rest of the session after a failure
  // The card has no room for it now: frame generation (its images and AMD's context, hundreds of MB
  // at 4K) would take video memory past the line where the budget starts releasing the caches, or
  // AMD's runtime ran out of it making the context. It is off meanwhile, looked at again every few
  // seconds, and `why` says how much it needs and how much is in use. Not a failure: the row stays.
  bool no_room = false;
  bool running = false;    // on: the swap chain is on the pacer's queue (the cap and the reducer follow)
  bool recovering = false; // waiting for ordinary presents before restarting after a timeout
  uint32_t refresh_hz = 0; // the display the window is on (its highest mode), 0 until read
  // HALF DISPLAY's cap in rendered frames a second (the floor of 97% of half the refresh rate), 0 where
  // it is not offered (a display under 100 Hz, or an unknown one): the player's own cap applies there.
  uint32_t half_display = 0;
  std::string why;         // not available, failed or no room: one plain sentence for the log and the launcher
};
FrameGenerationAvailability GetFrameGenerationAvailability();
void SetFrameGenerationWindowHidden(bool hidden);
void ResetFrameGenerationRecovery();
// Whether frame generation runs now (the swap chain is on the pacer's queue).
bool FrameGenerationRunning();
// The frame limiter's cap now: `player_limit` (fps_limit) normally, the frame generation cap
// (mcla_gpu_frame_generation_fps_limit) while it runs. 0 is uncapped. Counts rendered frames.
int32_t FrameGenerationFpsLimit(int32_t player_limit);

// --- DLSS frame generation (dlss_frame_generation.h) -------------------------------------------------
// NVIDIA's DLSS frame generation through Streamline, mcla_gpu_frame_generation = dlss (live), with
// mcla_gpu_frame_generation_multiplier beside it. Any thread.
struct DlssFrameGenerationAvailability {
  bool probed = false;         // the answer is final (Streamline has started and been asked)
  bool listed = false;         // the FRAME GENERATION row lists DLSS: an RTX 40 or 50 series card with the files
  bool supported = false;      // Streamline said it can run here now
  bool after_restart = false;  // listed, but runs from the next start (Vulkan: the device is made through
                               // Streamline only when it is saved at the start)
  bool failed = false;         // it was turned off for the rest of the session after a failure
  bool running = false;        // on: the swap chain is Streamline's proxy chain
  uint32_t max_multiplier = 2; // 2 to 4: the most the card takes (2 until the plugin has said)
  bool multiplier_choice = false;  // more than 2x is possible: the pause menu has the multiplier row
  uint32_t refresh_hz = 0;
  std::string why;             // not supported, or failed: one plain sentence for the log and the launcher
};
DlssFrameGenerationAvailability GetDlssFrameGenerationAvailability();
XessFgAvailability GetXessFrameGenerationAvailability();
void ReportXessProxyFailure(XessProxyFailure failure, bool device_lost);
void ClearXessProxyFailure();
const char* ActiveBackendFact();
// Whether DLSS frame generation runs now (the frame cap and the latency reducer follow).
bool DlssFrameGenerationRunning();
// The multiplier the setting comes to on this card: 2, 3 or 4.
uint32_t DlssFrameGenerationMultiplier();
// The frame limiter's cap now: `player_limit` normally, the frame generation cap
// (mcla_gpu_frame_generation_fps_limit; HALF DISPLAY is the display's rate over the multiplier) while it
// runs. 0 is uncapped. Counts rendered frames.
int32_t DlssFrameGenerationFpsLimit(int32_t player_limit);

#if defined(__APPLE__)
// Sets or clears a custom Metal swap chain drawable size (0, 0 = native window size).
// Used by FULLSCREEN mode on macOS to render at any custom resolution while keeping
// the display in native ProMotion refresh rate and HDR10/EDR without mode-switch flicker.
void SetCustomFullscreenResolution(uint32_t width, uint32_t height);
bool GetCustomFullscreenResolution(uint32_t& width, uint32_t& height);
#endif

}  // namespace mcla::gpu

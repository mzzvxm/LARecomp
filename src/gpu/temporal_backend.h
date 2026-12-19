#pragma once
// ===========================================================================
// MCLA GPU renderer -- temporal upscaler backends
// ===========================================================================
// The TemporalSystem (temporal.h) finds the
// anchor, jitters the scene, makes the depth and the motion vectors; a TemporalBackend turns
// colour + depth + vectors + jitter + camera into the picture the rest of the frame uses. This
// The two backends are AMD's FidelityFX upscaler (FSR 3.1, and FSR 4 where its provider loads;
// temporal_ffx.h) and NVIDIA's DLSS Super Resolution through Streamline (temporal_dlss.h), each at
// its vendor's five ratios (render size = output size over 1, 1.5, 1.7, 2 or 3: "Native AA" or
// "DLAA" to "Ultra Performance").
//
// The player's settings (REXCVAR, read every frame, saved by the menu like any cvar; a change takes
// effect at the next frame boundary once the new upscaler context is ready, temporal.h):
//   mcla_gpu_upscaler            off | fsr31 | fsr4 | dlss   "Upscaling"
//   mcla_gpu_fsr31_mode          native_aa | quality | balanced | performance | ultra_performance
//                                                            "FSR 3.1 Mode": 100%, 67%, 59%, 50%, 33%
//                                                            (live: the scene follows at a frame boundary)
//   mcla_gpu_fsr4_mode           the same                    "FSR 4 Mode"
//   mcla_gpu_dlss_mode           dlaa | quality | balanced | performance | ultra_performance
//                                                            "DLSS Mode": 100%, 67%, 58%, 50%, 33%
//   mcla_gpu_xess_mode           native_aa | ultra_quality_plus | ultra_quality | quality |
//                               balanced | performance | ultra_performance
//                                                            Saved for a XeSS backend. The
//                                                            reader accepts xess in mcla_gpu_upscaler.
//   mcla_gpu_upscaler_sharpness  0 .. 1                      "Sharpness" for FSR's RCAS pass
//                                                            (0 disables sharpening)
// A choice this PC cannot run is treated as Off and kept as it was saved (the menu does not list it);
// DLSS in a Vulkan game started without it is not turned off: the running path stays until a start.
//
// Rules of every backend (6.2):
//   When it runs.   Upscale() at the anchor, on the render thread, inside the frame's list and outside
//                   any render pass: the inputs are in the states the caller transitioned them to,
//                   the output is written, and the caller tells Plume that the list's cached state
//                   is stale (backend.h InvalidateAfterExternalWork).
//   Output.         The caller makes `output` and, when Upscale returns true, the texture cache's
//                   override makes every later fetch of the scene colour read it.
//   Failure.        Anything not ready or failing gives a plain frame: no override, the jitter off
//                   from the next frame, the backend unavailable for the session, one log line.
//   Sizes.          A mode the runtime does not take at the sizes asked for (DLSS fixes the render
//                   size of each mode for an output size, AskModes below) is refused, which is not a
//                   failure: no context is made for it, the backend stays available, and the caller
//                   goes on with the mode that runs (temporal.cpp ResolveDlssMode).
//   Threads.        Probe() starts a worker; contexts are created and destroyed on it (they take
//                   about 0.6 s and hundreds of MB at 4K for FSR, about 8 s for DLSS); Upscale() is
//                   render thread only; Status() and Ready() may be asked from any thread.
//   Contexts.       One is current (Request, Ready, Upscale). A second one can be prepared beside it
//                   (Prepare, PreparedReady) and take over between two frames (Commit): the
//                   player's change of upscaler or mode never leaves the picture without one.
//   Availability.   The pause menu lists what Status() says can run; unsupported or broken is not
//                   listed at all.
// ===========================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <plume_render_interface.h>

#include "gpu.h"

namespace mcla::gpu {

class Device;
class FrameRing;

const char* UpscalerCvarValue(Upscaler upscaler);
// False (and kOff in `*out`) for anything else.
bool ParseUpscaler(std::string_view text, Upscaler* out);
bool ParseUpscaleMode(std::string_view text, UpscaleMode* out);
// Whether the provider offers this quality mode.
bool ModeRuns(Upscaler upscaler, UpscaleMode mode);

// What the settings say now (cvars read; a mode that cannot run is Native AA).
struct UpscalerSettings {
  Upscaler upscaler = Upscaler::kOff;  // as saved, before the PC's availability is applied
  UpscaleMode mode = UpscaleMode::kNativeAa;
  float sharpness = 0.2f;              // 0 .. 1
};
UpscalerSettings ReadUpscalerSettings();
// The mode saved for `upscaler` (its own mode setting, whichever upscaler is chosen now; a mode that
// cannot run is Native AA).
UpscaleMode SavedUpscaleMode(Upscaler upscaler);

enum class BackendState : uint8_t {
  kUnknown,      // Probe has not run (or no backend is built in)
  kProbing,      // the worker is loading the runtime and asking it what it can do
  kAvailable,    // at least one upscaler can run
  kUnavailable,  // none can; `reason` says why
};

struct BackendStatus {
#if defined(__APPLE__)
  uint32_t metalfx_modes = 0;
  float metalfx_min_scale = 0;
  float metalfx_max_scale = 0;
#endif
  BackendState state = BackendState::kUnknown;
  bool fsr31 = false;     // the FSR 3.1 provider can run on this PC
  bool fsr4 = false;      // the FSR 4 provider really loads (its own query, not a GPU list)
  bool dlss = false;      // DLSS can run on this PC (the DLSS backend; its own query)
  bool failed = false;    // a creation or a dispatch failed: off for the rest of the session
  std::string reason;     // kUnavailable, or why it failed
  std::string provider;   // the running provider's name once a context exists
  uint64_t context_bytes = 0;  // video memory the ready context holds, as the runtime reports it
  uint64_t companion_bytes = 0;  // ... and the companion context beside it (RequestCompanion: DLSS Ray Reconstruction)
};

// One image of a dispatch.
struct TemporalImage {
  const plume::RenderTexture* texture = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  plume::RenderTextureFlags flags = plume::RenderTextureFlag::NONE;
};

// DLSS Ray Reconstruction's guide images (dlss_rr_rules.h): all at the render size, in SHADER_READ at the COMPUTE stage like the other inputs, linear
// (never sRGB); a null texture is a guide this frame does not have. Only a context made for ray reconstruction (BackendRequest::ray_reconstruction) reads them; the
// rules (rr::PlanTags) say which are required and what a missing or wrong one means. The guide pass (rr_guides.h) makes them (RrGuides::guides); TemporalSystem hands them to the dispatch (NoteRrGuides, TemporalInputs::ray_reconstruction).
struct TemporalGuides {
  TemporalImage diffuse_albedo;             // RGB linear
  TemporalImage specular_albedo;            // RGB linear
  TemporalImage normal_roughness;           // world normals, the linear roughness in alpha (packed) ...
  TemporalImage normals;                    // ... or the normals alone
  TemporalImage roughness;                  // ... and the roughness alone
  TemporalImage specular_motion;            // the reflection's motion, render pixels like the primary vectors
  TemporalImage specular_hit_distance;      // world units from the primary surface (the sky: 65504)
  TemporalImage responsivity;               // optional, signed [-1, 1]
  TemporalImage color_before_transparency;  // optional, the colour's format
};

// Everything a frame's dispatch reads (in the conventions the groundwork keeps).
struct TemporalInputs {
  uint64_t frame = 0;
  uint32_t render_size[2] = {};
  uint32_t output_size[2] = {};
  // R16G16B16A16_FLOAT, linear, scene referred, jittered; the depth: R32_FLOAT, 1 near / 0 far;
  // the vectors: RG16_FLOAT, render pixels, previous minus current, +y down, jitter removed. All
  // in SHADER_READ at the COMPUTE stage. The output: R16G16B16A16_FLOAT, GENERAL (unordered access).
  TemporalImage color;
  TemporalImage depth;
  TemporalImage motion;
  // Optional (texture null: none this frame): the reactive mask, R8_UNORM (R16_FLOAT on Vulkan: upscaler_mask_plan.h Storage) at the render size,
  // SHADER_READ at the COMPUTE stage like the others (upscaler_masks.h): how much of the pixel is a
  // layer no motion vector is right for, the cars' shadow decals, particles and light volumes. 0 to 1,
  // 1 rejects the pixel's history: FSR's reactive mask, DLSS's bias-current-colour and reactive hints.
  TemporalImage mask;
  // Optional likewise: the transparency and composition mask, R8_UNORM (R16_FLOAT on Vulkan), the same size and state: how
  // much of the pixel is car glass, whose pixel lock the upscaler should give up. 0 to 1: FSR's
  // transparencyAndComposition, DLSS's hint of that name.
  TemporalImage transparency;
  TemporalImage output;
  // Ray Reconstruction's guides (above), read only by a context made for it.
  TemporalGuides guides;
  // This dispatch is Ray Reconstruction's (dlss_rr_rules.h ChooseDispatch): the backend evaluates its companion context (RequestCompanion) with `guides`. Where that cannot be done (no
  // companion, or the guides are refused) it does the ordinary upscale instead, in the same call, and LastUpscaleUsedCompanion says so. False: the ordinary upscale.
  bool ray_reconstruction = false;
  // Debug lever (mcla_gpu_dlss_rr_test 3): the companion's evaluation of this dispatch fails as if Streamline had said no (nothing is recorded for it).
  bool test_rr_error = false;
  float jitter[2] = {};        // render pixels, +y down: what this frame's draws were moved by
  float motion_scale[2] = {1.0f, 1.0f};  // the vectors times this are render pixels
  float frame_time_ms = 16.667f;
  bool reset = false;          // the history starts again with this frame
  float camera_near = 0.1f;
  float camera_far = 1000.0f;
  float camera_fov_y = 1.0f;   // radians
  float sharpness = 0.0f;      // 0 .. 1; 0 sends no sharpening pass
  // The camera as Streamline's constants want it (DLSS; FSR does not read these): row-major
  // matrices of row vectors (v' = v M, as the game's constants are), without the jitter. The previous
  // clip space is this frame's own when the history starts again (clip_to_prev_clip is the identity).
  float camera_aspect = 1.0f;
  float view_to_clip[16] = {};         // the projection
  float clip_to_view[16] = {};
  float clip_to_prev_clip[16] = {};    // this frame's clip space to the frame before's
  float prev_clip_to_clip[16] = {};
  float camera_position[3] = {};       // world space
  float camera_up[3] = {};
  float camera_right[3] = {};
  float camera_forward[3] = {};
};

// What a context is made for.
struct BackendRequest {
  Upscaler upscaler = Upscaler::kOff;
  UpscaleMode mode = UpscaleMode::kNativeAa;
  uint32_t render_size[2] = {};
  uint32_t output_size[2] = {};
  // FSR only (mcla_gpu_fsr_debug_view, debug): the context is made with FidelityFX's debug
  // visualization on and its dispatches draw the runtime's own views into the output. Part of the
  // request, so that a change of the setting makes another context (UpscalerDebugView).
  bool debug_view = false;
  // DLSS only (dlss_rr_rules.h): the context is made for Ray Reconstruction, which denoises and upscales in one and replaces Super Resolution while
  // it is the plan. Part of the request, so that the choice changing makes another context (Prepare / Commit).
  bool ray_reconstruction = false;
  // XeSS's sizing inputs, so readiness can check the request against the same grid.
  Scale xess_output_scale = Scale::None();
  uint32_t xess_guest_size[2] = {};
  bool operator==(const BackendRequest& o) const {
    return upscaler == o.upscaler && mode == o.mode && render_size[0] == o.render_size[0] &&
           render_size[1] == o.render_size[1] && output_size[0] == o.output_size[0] &&
           output_size[1] == o.output_size[1] && debug_view == o.debug_view &&
           ray_reconstruction == o.ray_reconstruction &&
           xess_output_scale == o.xess_output_scale && xess_guest_size[0] == o.xess_guest_size[0] &&
           xess_guest_size[1] == o.xess_guest_size[1];
  }
};

// Whether a context for `upscaler` is wanted with FidelityFX's debug visualization (the cvar
// mcla_gpu_fsr_debug_view, read now): true only for FSR 3.1 and FSR 4, false for DLSS and Off.
bool UpscalerDebugView(Upscaler upscaler);

// Whether a runtime takes a mode at an output size. DLSS gives each mode one render size for an
// output size (Ultra Performance exactly, the others a range around it) and the scene is drawn at a
// size of the scale grid (upscale_sizes.h SolveUpscaleSize: multiples of 1/20 of the guest's 1280x720,
// 0.5x at the least), so a mode can be refused for a size only the grid cannot make: Ultra
// Performance at 1280x720 (it needs 427x240) or at 2560x1440 (853x480, the grid gives 832x468).
// FidelityFX takes any size.
enum class ModeVerdict : uint8_t { kUnknown, kRuns, kRefused };
// What the caller would draw for each DLSS mode and its output (host pixels).
struct ModeSizes {
  uint32_t output[2] = {};
  uint32_t render[kDlssModeCount][2] = {};
  bool operator==(const ModeSizes& o) const {
    for (size_t axis = 0; axis < 2; ++axis) {
      if (output[axis] != o.output[axis]) {
        return false;
      }
      for (size_t mode = 0; mode < kDlssModeCount; ++mode) {
        if (render[mode][axis] != o.render[mode][axis]) {
          return false;
        }
      }
    }
    return true;
  }
};
struct ModeVerdicts {
  ModeVerdict verdict[kDlssModeCount] = {};
  std::string why[kDlssModeCount];  // kRefused: what the runtime takes instead
};

class TemporalBackend {
 public:
  virtual ~TemporalBackend() = default;

  virtual const char* Name() const = 0;

  // Once, after the device exists. Cheap on the calling thread: the checks that need no runtime,
  // then a worker thread that loads it and asks it what it can do. Never throws, never blocks.
  virtual void Probe(Device& device, FrameRing& frames) = 0;
  // Any thread.
  virtual BackendStatus Status() const = 0;

  // Asks for a context for `request` (render thread, every frame it is wanted; the same request
  // again does nothing). A request that differs from the context's makes the old one go (retired
  // behind the frames that may use it: the FrameRing given to Probe) and the worker make the new one:
  // the frames in between are plain. The path that is running is asked for this way; a path that is
  // coming (a live change) is Prepare'd and Commit'ted, so that the old one works until the new one
  // is made.
  virtual void Request(const BackendRequest& request) = 0;
  // A context for exactly this request exists and nothing failed. Any thread.
  virtual bool Ready(const BackendRequest& request) const = 0;
  // The length of the jitter sequence the runtime wants for the ready context's sizes (FFX: its own
  // query, 8 x ratio^2), 0 when there is no context or the runtime has no say. Any thread.
  virtual uint32_t JitterPhaseCount() const { return 0; }
  // Make before break (a live change of upscaler or mode: temporal.h "Changing the path"). Asks for a
  // second context, for `next`, while the current one (Request's) goes on dispatching: the worker
  // makes it in a slot of its own, so nothing the frames use changes. The same request again does
  // nothing; a different one replaces the prepared one (what the worker makes for the old one is
  // freed when it is done). A request the current context already is, or is being made for, is not
  // made twice. Render thread, every frame it is wanted.
  virtual void Prepare(const BackendRequest& next) = 0;
  // A context for exactly this request exists, the current one or the prepared one. Any thread.
  virtual bool PreparedReady(const BackendRequest& next) const = 0;
  // The prepared context becomes the current one (the old one is retired behind the frames that
  // may use it): from now on Ready(next) holds and Upscale() uses it. False, nothing changed, when
  // there is no ready context for `next`. Render thread, between two frames.
  virtual bool Commit(const BackendRequest& next) = 0;
#if defined(__APPLE__)
  // Metal keeps the prepared context stable while the render targets move.
  // If either is unavailable, neither context nor targets are committed.
  virtual bool CommitWithTargets(const BackendRequest&, const std::function<bool()>&) {
    return false;
  }
#endif
  // The prepared request is not wanted any more: its context, made or being made, is freed. Render
  // thread.
  virtual void CancelPrepared() = 0;
  // No request any more: the context goes, as when a request changes, and the prepared one with
  // it. Render thread.
  virtual void Release() = 0;

  // Which modes the runtime takes at these sizes. AskModes (render thread, at every frame boundary;
  // the same sizes again does nothing) says which sizes the caller works at; the runtime finds out in
  // the background once it runs (DLSS: slDLSSGetOptimalSettings per mode, on the worker, never
  // starting Streamline for it: Probe, Request and Prepare do that) and keeps what it found per
  // sizes. Modes (any thread) reads it: kUnknown until it is known, kRefused with the reason once a
  // mode cannot run at those sizes, whether from the answer or from a context that was refused for
  // them. A refused mode is never asked for again at those sizes. The defaults: every mode runs.
  virtual void AskModes(const ModeSizes&) {}
  virtual ModeVerdicts Modes(const ModeSizes&) const {
    ModeVerdicts all;
    for (ModeVerdict& v : all.verdict) {
      v = ModeVerdict::kRuns;
    }
    return all;
  }

  // The caller found the backend unusable (its inputs never came right): the same as a failed
  // dispatch. Render thread.
  virtual void Fail(const std::string& reason) = 0;

  // Records the upscale into `list`. False when nothing was recorded: a failure (logged, and
  // Status().failed is set: the caller makes the frame plain and stops asking), or a runtime that
  // was busy (Busy: Status().failed stays clear, the frame is plain and the caller goes on).
  // Render thread.
  virtual bool Upscale(plume::RenderCommandList* list, const TemporalInputs& inputs) = 0;
  // A dispatch now would have to wait for the runtime, which is occupied making a context: DLSS's
  // Streamline serialises its API (slEvaluateFeature and slGetNewFrameToken are not thread safe) and
  // the first evaluation of a viewport, which makes the feature, holds it for the seconds NGX takes.
  // The frame is then plain and not jittered, and Upscale does not wait (it returns false at once if
  // the runtime got busy after this was asked). Only a context made while another one works can make
  // this true: a live change from one DLSS mode to another. FidelityFX never is. Any thread.
  virtual bool Busy() const { return false; }

  // Pre-warming (DLSS only; the defaults are for a runtime with no first-time work worth doing
  // early). The first feature of a kind that NGX makes in a process takes seconds (1.2 s to 8.4 s on
  // an RTX 5080), the later ones about 30 ms, even after every earlier one was freed. When this PC
  // can run the runtime, can switch to it while the game runs (DLSS: D3D12 only; a Vulkan game has
  // it only when it was the start's choice) and it was not the start's choice, the backend makes
  // one context per mode at the real sizes in the background, a few seconds after the game first
  // draws, and frees each at once (nothing is kept in video memory), so that the first live switch
  // to it takes tens of milliseconds, not seconds. The caller (temporal.cpp PrewarmDlss) drives it
  // from the render thread:
  //   PrewarmPending  a pre-warm is armed and not finished or dropped (one atomic read, any thread).
  //   PrewarmNext     the next step can be issued now: true with its mode in `*mode`. False when
  //                   none can (the runtime is still starting, a step is with the worker, or it is
  //                   over). The first call also starts the runtime's own start-up on the worker
  //                   when that was waiting for it (D3D12).
  //   Prewarm         the step, with the request the caller made for that mode (RequestFor). A
  //                   Request or Prepare for the runtime ends the pre-warm (the context asked for
  //                   is the worker's next job; the step in hand finishes first).
  virtual bool PrewarmPending() const { return false; }
  virtual bool PrewarmNext(UpscaleMode*) { return false; }
  virtual void Prewarm(const BackendRequest&) {}

  // Video memory (vram_room.h). The runtime's context for `request` was refused for want of room: the use
  // plus what it needs would pass the line the caches start releasing at, so it was not made (a context is
  // the one thing here that nothing can trim to fit). True while the wait after that refusal lasts; the
  // request is not asked of the worker meanwhile (Request and Prepare do nothing for it), and the caller
  // runs another path (temporal.cpp UpdatePath). After the wait it is false: the next Request or Prepare
  // asks again, and the answer is a context or a longer wait. The default is a runtime that makes no such
  // check (DLSS: Streamline gives no figure before a feature exists). Any thread.
  virtual bool NoRoom(const BackendRequest&) const { return false; }

  // A companion context (DLSS Ray Reconstruction; the defaults are for a runtime with none). The current context (Request) is the upscaler the player chose and is never given up for
  // it: the companion is a second context, for a request with BackendRequest::ray_reconstruction set, made in the background beside the current one (its feature is built on the worker
  // with the guide images, never by a frame) and kept ready while it is asked for. A dispatch with TemporalInputs::ray_reconstruction goes to it, any other to the current one; a frame
  // the companion cannot take (not made yet, the guides refused) is the current context's, so the upscale is never lost to it. A failing companion is dropped for the session and the
  // current context goes on (Status().failed stays clear).
  //   RequestCompanion   render thread, every frame it is wanted (the same request again does nothing; another one replaces it, the old context is retired behind the frames)
  //   ReleaseCompanion   not wanted any more: its context goes
  //   CompanionReady     the companion for exactly this request exists and was not dropped. Any thread.
  //   LastUpscaleUsedCompanion  the last Upscale() call that returned true ran the companion (render thread, read right after the call).
  virtual void RequestCompanion(const BackendRequest&) {}
  virtual void ReleaseCompanion() {}
  virtual bool CompanionReady(const BackendRequest&) const { return false; }
  virtual bool LastUpscaleUsedCompanion() const { return false; }
  //   CompanionSummary   one plain phrase for the census: what the companion's evaluations came to (render thread).
  virtual std::string CompanionSummary() const { return {}; }

  // GPU idle: the worker stops and every context goes.
  virtual void Shutdown() = 0;
};

// The FidelityFX backend, or null in a build without LARECOMP_FFX_SDK_DIR.
std::unique_ptr<TemporalBackend> MakeFfxBackend();
// The DLSS (Streamline) backend, or null in a build without the Streamline headers
// (LARECOMP_HAS_DLSS, cmake/FetchStreamline.cmake).
std::unique_ptr<TemporalBackend> MakeDlssBackend();

// mcla_gpu_upscaler_lazy_load (debug, read at the start; upscaler_load_policy.h): the runtimes load
// when first needed. False: the old behaviour (FidelityFX at every start, the DLSS warm-up five
// seconds after the first draw).
bool UpscalerLazyLoad();

// --- what the app's menu asks (gpu.h GetUpscalerAvailability) -----------------------------------
// The backends publish what can run (at the end of their probes and when something fails), the
// temporal system what is running.
void PublishUpscalerAvailability(bool probed, bool fsr31, bool fsr4);  // FidelityFX
void PublishDlssAvailability(bool probed, bool dlss, bool needs_setup, bool after_restart);
void PublishXeSSProbe(bool enabled, bool probed, bool available = false,
                      XeSSSrReason reason = XeSSSrReason::kNone);
void PublishXeSSModeVerdicts(bool known, uint32_t refused = 0, uint32_t pending = 0);
// DLSS: the modes (bit i = UpscaleMode i) that cannot run at the output the renderer works at
// (gpu.h UpscalerAvailability::dlss_modes_refused).
void PublishDlssRefusedModes(uint32_t refused);
void PublishRunningUpscaler(Upscaler running);
// DLSS is chosen but runs only from the next start: the upscaler the renderer keeps until then
// (what the path runs, not what the setting says; kOff when none runs or nothing is waiting).
void PublishKeptUpscaler(Upscaler kept);
// The settings ask for another path than the one running and its context is being made.
void PublishUpscalerSwitching(bool switching);
// The upscaler the settings choose was refused for want of video memory and something else runs (gpu.h
// UpscalerAvailability::no_room).
void PublishUpscalerNoRoom(bool no_room);
#if defined(__APPLE__)
// Used only when sizing the first scene. This is not the running Auto choice.
void PublishMetalFxStartupSizingMode(UpscaleMode mode);
void PublishMetalFxAutoMode(UpscaleMode mode);
void PublishMetalFxAutoFps(int fps);
void PublishMetalFxAvailability(bool probed, bool available, uint32_t modes = 31);
#endif

}  // namespace mcla::gpu

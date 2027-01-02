#pragma once
// ===========================================================================
// MCLA GPU renderer -- temporal upscaling and its frame inputs
// ===========================================================================
// The Renderer owns this component. Scene calls it on frames with a 3D view.
//
// At scale ratio 1, the scene is drawn at the size at which it is shown.
// The component handles:
//
//   Jitter.   A Halton(2,3) sub-pixel offset is added to SharedConstants::pos_offset, on the copy
//             of the shared constants a draw is about to upload (the memo keeps the unjittered
//             block), of the draws that go to the main view: the scene's colour and depth, found by
//             their exact EDRAM identity at 2x samples (the game's own layout, always; the host's
//             samples are fewer under an upscaler: msaa_level.h; 1x only for a game made without
//             MSAA, temporal_identities.h) and, behind the pause menu and on the map, at 4x (the
//             pause view, below), only before the
//             anchor and the composite marker, and only world draws (clipping and the viewport
//             transform on, not a rectangle list, a viewport as wide as the target). Everything
//             else keeps its position: the shadow maps, the reflections, the post chain, the UI.
//   Anchor.   The game's motion blur draw, found by its pinned shader pair and checked
//             structurally (its fetches 0 to 2, its colour target, c62). Its pixel shader constants
//             give the camera (temporal_camera.h), checked, and the cut state machine: a camera
//             cut, a change of size, a gap of more than 100 ms, a frame without an anchor before
//             it, or no usable previous matrix for the world gives `reset`.
//   State.    Per guest frame: whether the jitter is armed (the anchor was accepted in the frame
//             before), the jitter and its phase, the sizes, the camera, the anchor's bound
//             textures, the counts of draws; and the states of the run in the log.
//
// Views. The game draws the world twice over: the 3D scene in play (2 samples) and the world behind
// the pause menu, the race pause and the GPS map (the same identities at 4 samples:
// temporal_identities.h View). Both are the main view for everything above: the anchor draw runs
// in both with a camera of its own (a field of view of 25 degrees in play, 53.75 behind the pause
// menu, 25 on the map from a camera 9,000 units up with its near plane at about 8,000), the jitter
// moves the world's draws of both, and the scene's identities of both are drawn at the scene's
// scale (edram.h IsSceneKey). The run (the camera, the cut rule's step, the jitter's phase, the
// upscaler's history and the post chain's stand-in) belongs to one view kind at a time: the view of
// a frame is that of its first main view draw, and when it is not the kind of the frame before the
// run starts again (StartRun). The first frame of a view is plain (the anchor is accepted and its
// camera kept, no jitter, no upscale) and the next one is the history's first: after a pause
// opens, after it closes, and between a menu and the world. The camera of one kind is never
// compared with the other's, so a pause menu opening is one history restart, not a cut every
// time. Inside one kind the cut rule goes on as in play: the map's zoom and pan, and the pause
// camera's swing when the menu opens, are camera steps like any other and restart the history
// when the rule fires. Moving things in a paused world (water, foliage, anything animated) ghost
// as they do in play. A frame whose draws are of both kinds is not taken (kMixedView). The pause
// view's failures are its own: three of its jittered frames in a row that could not be taken or
// upscaled turn the pause view plain until the path changes (pause_disarmed_), and the game view
// and the upscaler are left alone.
//
// Step 1b (temporal_mv.h) adds to it, at the anchor, the passes that keep the scene's depth and make
// the motion vectors from this system's own camera history; the backend steps read `frame()`, `previous_camera()` and `motion().kept()` below.
//
// Step 2 (temporal_backend.h, temporal_ffx.h, temporal_dlss.h) adds the backends: with an upscaler
// chosen (mcla_gpu_upscaler: FSR 3.1, FSR 4, DLSS) and able to run, the system is on and the frame
// goes
//
//   BeginFrame   the chosen upscaler is asked for a context (render and output size of the last
//                accepted frame: ratio 1, "Native AA"); the jitter is armed only while the context is
//                ready, so a frame the upscaler cannot take is plain and never shakes.
//   anchor       after the depth and the vectors, the colour product the anchor reads, the depth and
//                the vectors go through the backend into the output image; a stand-in in the texture
//                cache (textures.h Override) makes every fetch of that product for the rest of the
//                frame read the output: the anchor's own fetch (patched in its constants here), the
//                tone map, the glow and the UI draw on it.
//   failure      a frame that cannot be upscaled is plain (no stand-in); three armed frames in a row
//                that could not be, or one failed dispatch or context, and the backend is off for the
//                session (one log line), the jitter stops, FXAA and SMAA come back.
//   AA           FXAA and SMAA are held off while an upscaler is chosen and can run. MSAA is held off
//                too: the host's level is 1 while an upscaler runs and the player's level comes back
//                when it stops (msaa_level.h; the game itself always draws its 2 sample layout).
//
// The post chain before the anchor. The game's first reads of the scene colour (the guest's post
// function makes a half-size downsample of it, then a quarter-size one, the log-luminance chain of
// the exposure, the bright pass and the bloom's blurs from those; the half-size image is also the
// motion blur's half-size layer) run before the anchor, so before the upscale, and would read the
// raw jittered scene: a glint smaller than a render pixel lands on one in some jitter phases and
// not in others, its bloom pulses with the jitter, and no upscaler can steady what is already in
// the bloom. While the scene is drawn smaller than the output (at the output's size the jitter
// was taken not to do this; mcla_gpu_upscaler_post_reads_output, a debug lever, asks the question
// again and gives those frames the same stand-in), those reads are given the previous frame's
// upscaled picture instead
// (StandInForPostChain): the same stand-in as after the anchor, set at the frame's first main view
// draw, while the output image still holds the frame before. Bloom and exposure are one frame late.
// After the upscale, the motion-blur draw gets its half-size scene colour from the current upscaled
// image so the layer it makes follows the same camera pose as its full-size scene colour. This
// draw reads the half-size image even with the game's motion-blur setting off. A camera cut can
// still show the view before it in the cut frame's bloom.
//
// The game double-buffers the scene colour: it draws the scene into one of a pair of resolve
// products (the same format, size and guest memory range apart) and alternates them every frame.
// The product this frame's reads name is the anchor's from two frames ago, not the last frame's,
// so the stand-in covers the last two products the anchor read (scene_colors_) and a read of
// either gets the picture. It ends where the anchor draw begins (BeforeTextures): the anchor's
// own fetch is then bound plain, and the anchor's stand-in, this frame's picture, takes over
// after the upscale. The summary counts the frames it was set in, the frames something read it
// before the anchor, and those reads: a run with the stand-in set and no read served means the
// reads name a product it does not cover.
//
// The upscaler renders the scene below the output resolution. With an upscaler in a
// mode below 100% the main view's colour and depth are made at a scale of their own (edram.h
// SceneScale: the sizing solver's scale for the mode (upscale_sizes.h SolveUpscaleSize).
// The render size is that scale over the guest's size, the output size the anchor's (an image of
// the screen), the jitter sequence follows the ratio and the scene's textures are sampled sharper
// (scene.cpp SceneBias).
//
// Changing the path (live). The path is the upscaler (off, FSR 3.1, FSR 4, DLSS), its mode and the
// render scale (the scale of the images of the screen, the upscaler's output); the scene's scale,
// the upscaler's context, the jitter's phase count, the history and the hold on FXAA and SMAA all
// belong to it. The game starts on the path the start decided (gpu.h GetStartUpscale, which made
// the scene's first targets, and the start's render scale, render_scale.h); after that the settings
// are read every frame, and when they ask for another path:
//   - Off is taken at the next frame boundary: the scene's targets are made again at the images of
//     the screen's scale (EdramTargets::SetScales), the temporal system turns itself off, the
//     context goes after 10 s (a quick switch back finds it).
//   - A path with a context is made first, and the old path runs meanwhile (make before break):
//     the backend is asked for a second context at the sizes the new path will have (the guest's
//     size at the new scene scale and at the output's; Prepare), and when it says it is ready
//     (PreparedReady: FSR 0.3 to 0.6 s, DLSS about 8 s) the switch is made at the next frame
//     boundary, before the frame's first draw: the scene's targets at the new scale, the context
//     taken over (Commit; the old one retires behind the frames that may use it), the jitter, the
//     history (it restarts: the scale changed and the new context's first dispatch resets) and the
//     AA hold follow the new path from that frame on, whole. A frame is never half on the old path.
//   - The render scale (mcla_gpu_resolution_scale, 0 = the screen's, the FSR1 preset) is part of the
//     path, and so is the output of an upscaler: while a temporal upscaler is the active choice the
//     scale is the screen's whatever the settings say (render_scale.h ChooseUpscalerOutputScale: the
//     window's 16:9 area, which is what the upscaler targets), and the scene is drawn at the mode's
//     share of it. ReadRenderScale reads it with the window's size at every frame boundary, so a
//     fullscreen toggle or a resized window moves the screen's scale and a preset's, and turning an
//     upscaler on or off moves the output between the settings' scale and the screen's. A scale is
//     taken once it has stood for kScaleSettle (a window dragged through many sizes, a row stepped
//     through many values, make no targets and no contexts for the steps in between), except that a
//     scale that moves because an upscaler went on or off is taken at once (the context is then made
//     for the output it will have, not for the old one first), then like any other change: with no
//     upscaler at the next boundary, with one after its new context (the output is another size) is
//     ready. EdramTargets::SetScales moves the scene's targets and every image of the screen
//     together, so that one switch covers a mode and a render scale changed at once.
//   - What is made per use rather than as a target follows in the first frame: the upscaler's output
//     image, the depth and the vectors, the frame layers, the HDR images and the post passes' images
//     are asked for at their sizes by the draws and the passes.
//   - A switch with the system already on goes on with the run (the camera, the cut rules) and
//     draws its first frame armed, upscaled by the new context. One from off has its first frame
//     plain, like the first frame of any run (see "Views": the anchor of a frame is accepted before
//     one is armed).
//   - If the targets cannot be made at the new scale (a 3x render scale is 4K: it can fail on a card
//     with little memory; so can an upscaler's output in a large window) nothing changes, it is
//     logged, the pause menu's RENDER SCALE row says "LIMITED" (gpu.h GetRenderScaleStatus) and the
//     change is asked again after a few seconds, then less often (a failed creation also asks the
//     video memory budget to release what is idle).
//   - DLSS takes one render size per mode for an output size, and the scene is drawn on the scale grid
//     (upscale_sizes.h SolveUpscaleSize: multiples of 1/20 of the guest's 1280x720, 0.5x at the least),
//     so a mode can be unable to run at an output: Ultra Performance at 1280x720 or 2560x1440. That
//     is not a failure of DLSS. The backend says which modes cannot run at the output the path is made
//     for (TemporalBackend::AskModes and Modes; the pause menu's DLSS mode row marks them "(N/A)"), and
//     UpdatePath asks for a mode that can: the setting's own when it runs; else the DLSS mode that runs
//     now, if it still can at that output (a mode picked in the menu that cannot run keeps what runs);
//     else the nearest one that can, toward higher quality first (a start or a render scale change
//     that left the setting's mode unable to run: Ultra Performance becomes Performance); else, when
//     no DLSS mode can, no upscaler at that output. The setting itself is never changed. One log line
//     says which and why (ResolveDlssMode).
//   - One case cannot keep the old path upscaled: from one DLSS mode to another. Streamline's API is
//     serialised and the new feature's creation holds it for seconds (TemporalBackend::Busy), so
//     those frames are plain and not jittered, at the old scene scale, until the feature exists.
//   - A choice that cannot run until the game is started again (DLSS in a Vulkan game started
//     without Streamline: gpu.h UpscalerAvailability::dlss_after_restart) changes nothing: the
//     choice is saved, the pause menu says RESTART, and the renderer keeps the path that runs, the
//     upscaler and the mode the scene is drawn for, as they were when it was picked, until the
//     restart. (Not the setting's own mode: the mode row on screen is the chosen upscaler's now.)
//     Picking something that can run drops it, and the switch is made as above.
// Each switch is logged: from, to, and how long the new path took to run its first frame. The
// host MSAA level follows the path once it has settled (UpscalerNext, PathSettled; msaa_level.h).
//
// With no upscaler chosen (or one this PC cannot run) no hook of the Scene does anything beyond one
// branch, no constant changes, no draw is added. With one on, the system jitters, reads the camera
// and logs: "[gpu] temporal: ..." lines, one for each change of what the frames are (no 3D scene,
// 3D scene, anchor missing or refused, running; the game view and the pause/map view apart) and a
// summary when the game exits.
//
// Threading: render thread only.
// ===========================================================================

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "constants.h"
#include "dlss_rr_rules.h"
#include "draw_decode.h"
#include "draw_state.h"
#include "edram.h"
#include "ray_regen_plan.h"
#include "render_scale.h"
#include "rr_guides.h"
#include "scale.h"
#include "shaders.h"
#include "temporal_backend.h"
#include "temporal_camera.h"
#include "temporal_identities.h"
#include "temporal_menu.h"
#include "temporal_mv.h"
#include "upscale_modes.h"
#include "upscaler_math.h"
#include "viewport.h"
#if defined(__APPLE__)
#include "metal_auto_hardware.h"
#include "metal_auto_feedback.h"
#include "metal_frame_log.h"
#endif

namespace mcla::gpu {

class ResolveCache;
class TextureCache;

class MirrorView;
class CarFrame;

class TemporalSystem {
 public:
  // Phases of the sequence at ratio 1: 8 x ratio^2, rounded up; at another
  // ratio the runtime's own count (FFX's query for the sizes) or that formula (JitterPhases).
  static constexpr uint32_t kPhasesAtRatio1 = upscaler_math::kPhasesAtRatio1;
  static constexpr uint32_t kMaxPhases = upscaler_math::kMaxPhases;
  // A longer gap between two anchors resets the history; the frame time is clamped to this.
  static constexpr double kMaxGapMs = 100.0;
  // Frames that were jittered, saw the main view, and had no accepted anchor, before the jitter is
  // switched off (until the upscaler is turned off and on): a safety net, the census saw none.
  static constexpr uint32_t kDisarmAfterMisses = 3;
  // A new state of the frames is logged once it has lasted this many frames.
  static constexpr uint32_t kModeDebounce = 5;
  // Frames in a row with the post chain's stand-in set and no read before the anchor served by it,
  // before a warning (once): the reads name a scene colour product the stand-in does not cover.
  static constexpr uint32_t kPostUnservedWarn = 120;

  // The kinds of main view draw: colour and depth, colour only (the pass "k_2_10_10_10_FLOAT@1024
  // pitch 1280 2x | no depth" of the census, under 22 draws a frame), depth only (the occlusion
  // draws, 256 a frame at dusk and night).
  enum Kind : uint32_t { kColorDepth, kColorOnly, kDepthOnly, kKinds };
  // Why a main view draw is not a world draw (a draw may have several).
  enum GateBit : uint32_t {
    kGateClipOff = 1u << 0,        // clipping disabled: a screen-space draw
    kGateNoViewport = 1u << 1,     // the viewport transform is off
    kGateRectList = 1u << 2,       // a rectangle list (the clears, the fog quad)
    kGateNarrow = 1u << 3,         // a viewport narrower than the target
  };
  // Why the history starts again (a bit each).
  enum ResetBit : uint32_t {
    kResetFirst = 1u << 0,       // no accepted anchor in the frame before (first, a menu, loading)
    kResetCut = 1u << 1,         // the camera cut rule fired
    kResetSize = 1u << 2,        // the frame's size or the scene's scale changed
    kResetTime = 1u << 3,        // more than kMaxGapMs since the previous anchor
    kResetNoPrevious = 1u << 4,  // the world's previous matrix (c69) is not usable
    kResetView = 1u << 5,        // the view changed: the frame before was of the other kind (or none)
    kResetRequest = 1u << 6,     // the game asked for a cut at this frame (cut_request.h, the scene camera)
  };
  static constexpr uint32_t kResetReasons = 7;
  // What the anchor test said of the frame.
  enum class AnchorStatus : uint8_t {
    kNotSeen,         // the frame has no anchor draw (or the system did not see it prepared)
    kAccepted,
    kNoMainView,      // an anchor draw but no main view draw before it
    kMixedView,       // main view draws of both kinds (game and pause/map samples) in one frame
    kFetches,         // fetches 0 to 2 are not the colour, stencil and depth textures at one size
    kTarget,          // its colour target is not the half-size float image
    kFrameSize,       // temporal_camera.h Reject
    kConstants,
    kViewProjection,
    kViewInverse,
    kLens,
    kCount,
  };

  // What the Scene tells of a prepared draw, after its texture tables are filled and before its
  // constants are uploaded.
  struct DrawFacts {
    const DrawView* view = nullptr;
    const XenosState* state = nullptr;
    const ConstantBanks::Banks* banks = nullptr;  // the draw's own constants
    const ShaderStore::Entry* ps = nullptr;       // null: depth only
    const ViewportInfo* viewport = nullptr;
    Scale scale;                                  // of the draw's targets
    const EdramKey* color0 = nullptr;             // null: no colour output
    const EdramKey* depth = nullptr;              // null: no depth target
  };

  // The textures the anchor draw binds: what the motion vector pass reads, as
  // the draw's own fetch constants and the table the shaders index (SharedConstants::texture_2d,
  // the bindless slot and the gamma bit).
  struct AnchorTextures {
    bool bound = false;
    uint32_t fetch[3][6] = {};  // the six dwords of fetch slots 0 (scene colour), 1 (stencil view
                                // of the depth, vehicle ID in its stencil byte >> 2), 2 (depth, 1 near)
    uint32_t table[3] = {};
  };

  // Everything of the frame being recorded or, between EndFrame and the next BeginFrame, of the
  // last one.
  struct FrameState {
    uint64_t frame = 0;  // guest frames since the switch was turned on
    uint32_t slot = 0;   // the frame's upload slot

    // Jitter. `jitter` is what this frame's gated draws were moved by, in host pixels of the main
    // view, +y down (zero when not armed). The projection of the vertex shader epilogue shifts
    // the image by +x to the right and +y down by that much.
    bool armed = false;
    // What the frame boundary knows of whether Ray Reconstruction takes this frame (RawModes adds the view); all false with the plan not RR.
    rr::RawFrame raw;
    bool raw_counted = false;   // RawModes counted this frame's answer already (the census)
    bool raw_any = false;       // some effect was told to run raw in this frame
    bool used_rr = false;       // the backend accepted Ray Reconstruction for this frame
    uint32_t jitter_index = 0;  // 0 .. phase_count - 1
    uint32_t phase_count = kPhasesAtRatio1;
    float jitter[2] = {};
    double ratio = 1.0;  // output size over render size, per axis: 1 until the scene is drawn smaller

    // The main view (before the anchor): the game view's 2 samples (1 for a game made without MSAA)
    // or the pause/map view's 4.
    Scale scale = Scale::None();  // of the first main view draw's targets
    uint32_t samples = 0;         // guest samples of the first one: 2, 1 or 4
    temporal::View view = temporal::View::kPlay;  // the kind of the first one: the frame's view
    // The run started with this frame's view: the frame before was of the other kind or had no 3D
    // scene (StartRun), so the frame is plain and its history starts again.
    bool view_changed = false;
    uint32_t other_view_draws = 0;  // draws of the other kind in the same frame (kMixedView)
    std::array<uint32_t, kKinds> main_draws{};
    std::array<uint32_t, kKinds> jittered{};
    bool composite_seen = false;
    // The stencil IDs (bit k, 0 to 23) the main view's draws wrote before the anchor: the vehicles
    // whose matrices the vector pass may use (vehicle_motion.h).
    uint32_t stencil_ids = 0;

    // The anchor.
    uint32_t anchors = 0;         // anchor draws seen (a second one is ignored)
    bool anchor_seen = false;
    bool anchor_ok = false;       // accepted: `camera` and the fields below are valid
    AnchorStatus anchor_status = AnchorStatus::kNotSeen;
    temporal::Camera camera;
    uint32_t reset = 0;           // ResetBit: this frame starts the history again
    bool cut_requested = false;   // NoteRequestedCut: the game asked for a cut at this frame
    temporal::Cut cut;            // the cut test against the frame before (when there was one)
    float frame_time_ms = 1000.0f / 60.0f;  // between this anchor and the one before, 1 to 100
    uint32_t guest_size[2] = {};   // c62: the frame in guest pixels
    uint32_t render_size[2] = {};  // the main view in host pixels (guest size at the scene's scale)
    // What the upscaler makes: the anchor draws into an image of the screen, whose
    // scale is the output's however much smaller the scene was drawn.
    Scale output_scale = Scale::None();
    uint32_t output_size[2] = {};  // the guest size at output_scale
    AnchorTextures anchor_textures;
    // The camera as Streamline's constants want it (DLSS Super Resolution reads it from the
    // TemporalInputs it is given; DLSS frame generation, which presents later, from here): filled
    // at the anchor while the vectors are kept (RequestVectors), `valid` false before and
    // without. Row-major matrices of row vectors, no jitter; the previous clip space is this
    // frame's own when the history starts again (clip_to_prev_clip is then the identity).
    struct StreamlineCamera {
      bool valid = false;
      float view_to_clip[16] = {};
      float clip_to_view[16] = {};
      float clip_to_prev_clip[16] = {};
      float prev_clip_to_clip[16] = {};
      float aspect = 1.0f;
    };
    StreamlineCamera streamline_camera;

    // The upscaler (step 2).
    Upscaler upscaler = Upscaler::kOff;  // the chosen one when this PC can run it, else off
    bool backend_ready = false;          // its context exists for the sizes of the last frame
    bool upscaled = false;               // the output is made and the stand-in set for this frame
    uint32_t anchor_color_slot = 0;      // the bindless slot the anchor's colour fetch reads instead
    bool anchor_half_scene = false;      // the anchor takes a half-size RGBA scene colour
    bool anchor_half_scene_made = false; // its replacement has this frame's colour
    // The post chain before the anchor reads the previous frame's output (StandInForPostChain).
    bool post_checked = false;           // the frame's first main view draw decided
    bool post_on_previous = false;       // the stand-in is set for the post chain (until the anchor)
    bool post_counted = false;           // the reads it served are counted (CountPostStandIn)
    bool post_read_previous = false;     // a pre-anchor fetch read the preceding scene colour
    uint32_t post_products = 0;          // scene colour products the stand-in covers
    uint64_t post_binds_at_set = 0;      // TextureCache::override_binds() when it was set
  };

  // True while an upscaler was chosen and able to run at the start of the frame being recorded (or
  // frame generation asked for the vectors, below): the Scene's hooks do nothing otherwise.
  bool active() const { return enabled_; }
  // The Scene, at the anchor draw and before NoteTemporal: the game asked for a cut at this frame (cut_request.h), so the frame's
  // history starts again whatever the cut rule says of the camera. For this frame only.
  void NoteRequestedCut() {
    if (enabled_ && frame_open_) {
      frame_.cut_requested = true;
    }
  }

  // Frame generation (frame_generation.h) wants each frame's depth and motion vectors, camera and cut
  // state with or without an upscaler. While true and no upscaler runs, the system is on for them
  // only ("vectors only"): it finds the anchor, reads the camera and keeps the depth and the vectors,
  // and moves nothing: no jitter, no stand-in, no hold on FXAA, SMAA or MSAA, no context. With an
  // upscaler running it changes nothing (the upscaler keeps the system on). Taken at the next frame
  // boundary (BeginFrame). Render thread.
  void RequestVectors(bool wanted) { vectors_wanted_ = wanted; }
  // The same for DLSS frame generation (dlss_frame_generation.h), which runs instead of the FSR one
  // and asks every frame of its own: the system is on for the vectors while either wants them.
  void RequestVectorsForDlssFrameGeneration(bool wanted) { vectors_wanted_dlssg_ = wanted; }
  void RequestVectorsForXessFrameGeneration(bool wanted) { vectors_wanted_xessg_ = wanted; }
  void RequestCaptureVectors(bool wanted) { vectors_wanted_capture_ = wanted; }

  // The passes of step 1b (temporal_mv.h) need the device; nothing is made until the first anchor.
  // `textures` and `resolve`: the stand-in for the scene colour and the product it replaces.
  // Probes the upscaler backend (a worker thread; nothing on this one). `edram`: the scene's
  // targets, whose scale a change of path moves.
  void Initialize(Device& device, FrameRing& frames, HostPasses& passes,
                  PassTiming& pass_timing, TextureCache& textures, ResolveCache& resolve,
                  EdramTargets& edram);
#if defined(__APPLE__)
  void SetMetalAutoRefresh(uint32_t hz) { metal_auto_refresh_ = hz; }
#endif
  // GPU idle, before HostPasses and the BindlessHeap shut down.
  void Shutdown();

  // The Renderer opened the frame's first list (frame slot `slot`, `list` the open list, nothing
  // recorded in it yet and outside a render pass). Reads the upscaler's settings, and at a frame
  // boundary changes the path they ask for once it is ready (see above).
  void BeginFrame(uint32_t slot, plume::RenderCommandList* list);
  // A draw of the frame about to have its textures bound (before FillTextureTables): the anchor
  // draw ends the stand-in the post chain was given, so that its own colour fetch is bound plain
  // (the anchor's stand-in, with this frame's picture, is set after the upscale; a frame whose
  // anchor is not upscaled keeps the plain binding).
  void BeforeTextures(const DrawRecord& record) {
    if (frame_.post_on_previous && record.ps_identity == temporal::kAnchorPs &&
        record.vs_identity == temporal::kAnchorVs) {
      DropPostStandIn();
    }
  }
  // A prepared draw of the frame, after FillTextureTables and before UploadConstants: finds the
  // main view's draws and moves them (`shared` is the draw's own copy), finds the anchor and reads
  // the camera. True when this draw is the anchor, it was taken and its passes are due: the Scene
  // then ends its render pass, calls RecordAnchorPasses and forgets its list state.
  bool OnDraw(const DrawFacts& facts, SharedConstants& shared);
  // The anchor's passes (depth, motion vectors, the checks' copies) into `list`, outside any render
  // pass. False when nothing was recorded.
  // With an upscaler running it also records the upscale and sets the stand-in for the scene colour.
  bool RecordAnchorPasses(plume::RenderCommandList* list);
  // The anchor draw's own constants after RecordAnchorPasses: its colour fetch reads the upscaler's
  // output when there is one this frame.
  void PatchAnchor(SharedConstants& shared) const;
  // The host MSAA level follows the path (msaa_level.h): 1 while an upscaler runs, the player's
  // otherwise. UpscalerNext: the path UpdatePath is steering the frames to (`next_`: what the
  // settings ask for once DLSS's size rules and a choice that waits for a restart are applied) is
  // an upscaler. It is true before the path has changed and false before it is taken off, so the
  // level's pipelines are made meanwhile. PathSettled: the start's path was taken and no path or
  // render scale change is waiting or being made (UpdatePath has said so this frame), so the targets
  // may be remade for the level without meeting the path's own remake. Render thread.
  bool UpscalerNext() const { return next_ != Upscaler::kOff; }
  Upscaler SceneUpscaler() const { return effective_; }
  // On render-thread exit, after recording stops and the GPU work drains.
  bool HasXeSSBackend() const { return xess_ != nullptr; }
  void ShutdownXeSSOnRenderThread();
  bool PathSettled() const { return path_adopted_ && !change_pending_ && !stage_.active; }
  // D8: whether FXAA and SMAA are held off this frame (an upscaler is chosen and can run). Logs
  // once per change when `aa_asked` (mcla_gpu_aa is not off).
  bool HoldsAaOff(bool aa_asked);
  // DLSS Ray Reconstruction (dlss_rr_rules.h). The guide pass (rr_guides.h) makes the frame's guide images and RecordRrGuides hands them over here right after it,
  // with whether the frame's G-buffer planes allowed them (NoteRrGuides: the pass's guides() and ready()). Last frame's word is this frame's plan (UpdateDenoiserPlan); this frame's is the
  // dispatch's (ChooseRrDispatch). Render thread, before the upscale.
  //
  // THE TWO CONTEXTS. Super Resolution's context is the upscaler's own and never goes: it takes every frame Ray Reconstruction cannot (the pause world, the garage, the map, a cutscene, the first
  // frames, a frame whose guides are missing or refused, the seconds the RR context is being made). Ray Reconstruction's is the DLSS backend's companion context (TemporalBackend::RequestCompanion),
  // asked for by ManageRrContext while the plan wants it (rr::ContextWanted: RR is the choice, or would be once the guides are there), made in the background with the guide images of its
  // warm-up, kept 600 frames after the want stops (rr::ContextKeeper) and released after that. The switch between them is live: the plan, the room check (RrRoomOk) and the frames' own
  // guides decide every frame, nothing restarts. A dispatch that is Ray Reconstruction's carries the guides and TemporalInputs::ray_reconstruction; where the backend cannot take it
  // (guides refused, a Streamline hold) it does Super Resolution's in the same call. Three failed evaluations in a row, or a feature that cannot be made, drop RR for the session
  // (dlss::RayReconstructionFacts::failed -> Why::kRrFailed): the upscaler goes on as Super Resolution, never "DLSS off for the session". The jitter sequence is 32 positions or more while RR
  // may run (rr::RuntimePhaseCount).
  void NoteRrGuides(const TemporalGuides& guides, bool ready) {
    rr_guides_ = guides;
    rr_guides_ready_ = ready;
  }
  // The plan this frame: whether Ray Reconstruction does the denoising and the upscale (and why not).
  const rr::Plan& DenoiserPlan() const { return rr_plan_; }
  // Which effects run RAW this frame, because Ray Reconstruction takes the frame and is their denoiser (dlss_rr_rules.h RawModes: the plan says RR, its context is made, nothing failed, the frame is
  // upscaled and the play view, and the effect's own debug switch is on). Asked by the effects at their trigger (Scene), after the frame's main view is known; with the plan not RR it says "not raw" for
  // every effect and nothing else happens (no log, no count). Logs the answer each time it changes once the plan has been RR. Render thread.
  rr::RawModes RawModes();
  bool RayReconstructionUsed() const { return frame_.used_rr; }
  // AMD FSR RAY REGENERATION (ray_regen_plan.h): the plan is made at the frame boundary beside DLSS Ray Reconstruction's (UpdateDenoiserPlan: the DENOISER row, the effects that are
  // on, the runtime, the video memory; the context is made while the plan is on and freed after rr::kContextHoldFrames), and the effects ask at their trigger which of them are Ray Regeneration's this
  // frame: the twin of RawModes() (the effect's own debug switch is the A/B; no upscaled frame is needed). With the plan not Ray Regeneration (every PC but a Radeon RX 9000 with the row on its value) it
  // says "not Ray Regeneration's" for every effect and nothing else happens. The frame's jitter, render pixels +y down, is what the effect's guide pass takes the jitter out with.
  rayregen::SignalModes RegenModes();
  void NoteTriggerSamples(uint32_t samples) { trigger_samples_ = samples; }
  void FrameJitter(float out[2]) const {
    out[0] = frame_.jitter[0];
    out[1] = frame_.jitter[1];
  }
  float RenderToOutput() const { return float(1.0 / frame_.ratio); }
  const rayregen::Planner& RegenPlanner() const { return regen_; }
  // The effects' hit distance images of this frame (R16_FLOAT at the render size; null where an effect did not write one), handed over by Scene after the trigger's passes and read by the guide
  // pass at the anchor (rr_guides.h Inputs::hit): [0] the screen-space reflections', [1] the cars' ray traced reflections'. Forgotten at the next frame boundary.
  bool WantsRrHitImages() const;
  void NoteRrHit(const HostImage* ssr, const HostImage* car_refl) {
    rr_hit_[0] = ssr;
    rr_hit_[1] = car_refl;
  }
  // the bounce light's per-pixel pass's hit distance image of this frame (RG16F at the pass's own size, the distance in x; null where the pass did not run raw, or its switch leaves the hit distance
  // out), handed over by Scene after the trigger's passes: the guide pass reads it as the LAST choice of its hit distance (rr_guides.h Inputs::bounce_hit). Forgotten at the next frame boundary.
  void NoteRrBounceHit(const HostImage* bounce) { rr_bounce_hit_ = bounce; }
  // The guide pass (rr_guides.h): made and owned by the Renderer, run by RecordUpscale right before the backend is given the frame, and asked at each frame boundary (UpdateDenoiserPlan) whether
  // it is wanted. RecordRrGuides passes its guides() and ready() to NoteRrGuides. Null: no guide pass (a build or a Renderer without one).
  void SetRrGuidePass(RrGuides* pass) { rr_pass_ = pass; }
  // The rear view (mirror_view.h): its HUD stamp is drawn again over the upscaler's output. Null: none.
  void SetMirrorView(MirrorView* mirror_view) { mirror_view_ = mirror_view; }
  // The HUD mirror in the kept images, left, top, right, bottom in render pixels; all zero without one.
  const int32_t* hud_mirror() const { return hud_mirror_; }
  // Which stencil IDs are the player's car, for FSR frame generation's depth (temporal_mv.h).
  void SetCarFrame(CarFrame* cars) { car_frame_ = cars; }
  // The composite marker: the UI starts.
  void OnComposite();
  // The guest's present: the frame ends, the state machine moves on, the log.
  void EndFrame();
  // The renderer shuts down: the last summary.
  void Finish();

  // The frame being recorded (valid fields as documented above), or the last one.
  const FrameState& frame() const { return frame_; }
#if defined(__APPLE__)
  metal_frame_log::FeedbackInfo MetalAutoFeedback(uint64_t frame, bool gameplay) const;
  void ProcessMetalAutoFeedback();
#endif
  // The camera of the frame before when its anchor was accepted and this frame follows it
  // directly (null: the history starts again).
  const temporal::Camera* previous_camera() const { return ran_last_ ? &last_camera_ : nullptr; }
  // The depth and motion vector images kept for the last frame (temporal_mv.h Kept: sizes, formats).
  const TemporalMotion& motion() const { return motion_; }
  // The upscalers' masks (upscaler_masks.h): the Scene draws shadow decals, particles, light volumes
  // and glass again into their coverage images while an upscaler runs (scene.cpp PrepareUpscalerMask,
  // RecordUpscalerMask).
  UpscalerMasks& masks() { return motion_.masks(); }
  // The video memory the temporal path holds now: the upscaler's output image, the depth and the
  // vectors at the render size, and the runtime's own context as it reports it (about 500 MB at
  // 4K for FSR). Render thread (the backend's status is read under its lock).
  uint64_t HeldBytes() const;

 private:
  friend struct MetalAutoFrameTest;
  using Clock = std::chrono::steady_clock;
  void EndActiveFrame(bool upscaled);

  // What the frames are, for the log.
  // The pause/map view's modes are its own, so a change between the two views is a change of mode.
  enum class Mode : uint8_t { kNoScene, kNoAnchor, kRunning, kNoAnchorPause, kRunningPause, kCount };

  struct Window {
    uint64_t frames = 0;
    uint64_t armed = 0;
    uint64_t modes[size_t(Mode::kCount)] = {};
    uint64_t anchor_status[size_t(AnchorStatus::kCount)] = {};
    uint64_t resets = 0;
    uint64_t reset_reasons[kResetReasons] = {};
    uint64_t cut_distance = 0;  // camera cuts by clause (a cut may have several)
    uint64_t cut_turn = 0;
    uint64_t cut_fov = 0;
    // What each view did (a 3D scene frame is counted in the view of its first main view draw).
    uint64_t view_frames[temporal::kViewCount] = {};      // 3D scene frames
    uint64_t view_anchors[temporal::kViewCount] = {};     // ... whose anchor was taken
    uint64_t view_armed[temporal::kViewCount] = {};       // ... that were jittered
    uint64_t view_upscaled[temporal::kViewCount] = {};    // ... that were upscaled
    uint64_t view_resets[temporal::kViewCount] = {};      // ... whose history started again
    uint64_t view_cuts[temporal::kViewCount] = {};        // ... of them, by the camera cut rule
    uint64_t view_draws[temporal::kViewCount] = {};       // main view draws before the anchor
    uint64_t view_moved[temporal::kViewCount] = {};       // ... of them moved by the jitter
    // The upscaler: frames it ran in, and the frames with an upscaler chosen that it did not run in.
    uint64_t upscaled = 0;
    uint64_t upscale_plain_not_ready = 0;  // no context yet (or the sizes changed): plain, no jitter
    uint64_t upscale_plain_first = 0;      // the first frame of a view (no history): plain
    uint64_t upscale_plain_no_vectors = 0;
    uint64_t upscale_plain_no_color = 0;   // the colour product could not be had as an input
    uint64_t upscale_resets = 0;           // upscaled frames the history started again in
    uint64_t post_stand_in_set = 0;        // frames the post chain was offered the previous output
    uint64_t post_on_previous = 0;         // ... of them, frames a read before the anchor got it
    uint64_t post_reads_served = 0;        // reads before the anchor the stand-in served
    // Ray Reconstruction: upscaled frames that were its own, the frames the plan wanted it for that Super Resolution took instead (by rr::DispatchWhy), and of the frames that were
    // asked to be RR's the ones the backend refused and gave to Super Resolution in the same call.
    uint64_t rr_frames = 0;
    uint64_t rr_sr_frames[size_t(rr::DispatchWhy::kCount)] = {};
    uint64_t rr_backend_fallbacks = 0;
    // Frames an effect was asked to run raw (by effect: rr::RawEffect), and of the frames that were asked for any effect the ones that Super Resolution took after all (the guide pass's pipeline
    // was being made, the backend refused the guides or an evaluation failed: the noise of those frames is not cleaned).
    uint64_t rr_raw_frames[size_t(rr::RawEffect::kCount)] = {};
    uint64_t rr_raw_but_sr = 0;
    // The last accepted camera, for the line.
    bool have_camera = false;
    temporal::Camera camera;
    uint32_t render_size[2] = {};
  };

  void SetEnabled(bool enabled);
  // At a frame boundary: the system goes on or off for RequestVectors.
  void SyncVectors();
  // On for the vectors alone: nothing is jittered or replaced.
  bool VectorsOnly() const { return vectors_on_ && effective_ == Upscaler::kOff; }
  void OnMainView(const DrawFacts& facts, const temporal::MainMatch& match, SharedConstants& shared);
  // The first main view draw of a frame is of `view`, which is not the kind the run belongs to: the
  // run starts again (see "Views" above) and the frame BeginFrame armed for the old kind is plain.
  void StartRun(temporal::View view);
  // The jitter is off for `view`: the game view's safety net tripped (disarmed_) or the pause view's.
  bool ViewDisarmed(temporal::View view) const {
    return view == temporal::View::kPause ? pause_disarmed_ : disarmed_;
  }
  bool OnAnchor(const DrawFacts& facts, const SharedConstants& shared);
  static uint32_t EvaluateGate(const XenosState& state, const DrawRecord& record,
                               const ViewportInfo& viewport, Scale scale);
  // Structure of the anchor: its fetches and its target. Fills `*width`, `*height` (the fetches'
  // size) and `*why` on a refusal.
  AnchorStatus CheckAnchor(const DrawFacts& facts, uint32_t* width, uint32_t* height,
                           std::string* why) const;
  static Mode ModeOf(const FrameState& frame);
  void NoteMode(Mode mode, const FrameState& frame);
  void Report();
  // The game's per-vehicle slots in a pause view frame, which are not used there (temporal_menu.h): counted, and how far a
  // vehicle's own motion in them is (a still car under an orbiting camera must be the identity: 0 and 0 degrees), so a run
  // says whether they could have been trusted. Called for an accepted anchor of the pause view.
  void ProbePauseSlots(const uint8_t* ps_bank, uint32_t stencil_ids);
  void ResetRun();

  bool enabled_ = false;
  bool vectors_wanted_ = false;  // RequestVectors
  bool vectors_wanted_dlssg_ = false;  // RequestVectorsForDlssFrameGeneration
  bool vectors_wanted_xessg_ = false;
  bool vectors_wanted_capture_ = false;
  bool vectors_on_ = false;      // SyncVectors acted on it
  bool frame_open_ = false;  // BeginFrame ran and no present has ended the frame yet
  uint64_t frame_number_ = 0;
  FrameState frame_;

  // The run: what the frames before this one left.
  bool ran_last_ = false;    // the previous frame's anchor was accepted
  temporal::Camera last_camera_;
  // What the camera did in its last two steps (position, turn, lens), what the cut rule judges the
  // next one against; empty at the first step of a run and after a cut.
  temporal::CutMotion last_cut_motion_;
  Scale last_scale_ = Scale::None();
  double last_anchor_ms_ = 0.0;  // the scene clock's (mc::cinematic::SceneClockNowMs) time of the last accepted anchor
  uint32_t jitter_index_ = 0;  // advances in frames whose anchor was accepted
  bool lever_zero_jitter_ = false;        // what NoteLeverChanges last saw
  bool lever_post_reads_output_ = false;
  uint32_t misses_ = 0;
  bool disarmed_ = false;
  // The kind of view the run belongs to (the camera, the step, the history): the last frame with a
  // main view's. A frame of the other kind starts the run again (StartRun).
  temporal::View run_view_ = temporal::View::kPlay;
  // The pause/map view's own safety net: kDisarmAfterMisses of its frames in a row that were jittered
  // and not taken or not upscaled turn its jitter off until the path changes. The game view and the
  // upscaler are left alone.
  uint32_t pause_misses_ = 0;
  bool pause_disarmed_ = false;
  // Frames in a row whose history restarted for a reason of their own: while they last the jitter is held at zero
  // (temporal_menu.h), so a world the upscaler cannot accumulate does not shake. jitter_hold_lines_ limits its log.
  temporal::JitterHold jitter_hold_;
  uint32_t jitter_hold_lines_ = 0;
  struct PauseSlotCounts {
    uint64_t frames = 0;     // accepted pause view anchors
    uint64_t with_ids = 0;   // ... that had vehicle IDs written before them
    uint64_t asked = 0;      // IDs asked, usable (sane and rigid), not sane, not rigid, anchors with no usable world matrix
    uint64_t taken = 0;
    uint64_t not_sane = 0;
    uint64_t not_rigid = 0;
    uint64_t no_world = 0;
    uint64_t moving = 0;     // usable rows whose own motion is over 5 cm or 1 degree (a still car's is 0)
    double max_move = 0.0;   // the largest own motion of a usable row, world units
    double max_turn = 0.0;   // ... and the largest turn, degrees
  };
  temporal::PlayerHold player_hold_;  // the player's car's last motion from the game's slot (vehicle_motion_rules.h)
  PauseSlotCounts pause_slots_;

  // Step 1b: the passes and what they keep (temporal_mv.h), and what the anchor told them.
  TemporalMotion motion_;
  TemporalMotion::Frame pending_;
  bool pending_ready_ = false;

  // Step 2: the upscaler. `wanted_` is what the settings and this PC's answer make of the player's
  // choice, read at BeginFrame; `effective_` and `mode_in_use_` are the path the frames follow.
  void ReadUpscalerChoice();
  // Whether `upscaler` has a backend here and the PC's answer says it can run now.
  bool CanRun(Upscaler upscaler, const UpscalerAvailability& available) const;
  // The live change of path (above). UpdatePath runs at a frame boundary: it takes the start's path
  // the first time, then compares the path with what the settings want and prepares, switches or
  // waits. SwitchPath makes the switch (false: the scene's targets could not be made, nothing
  // changed). The stage is the new path while its context is being made.
  void UpdatePath(plume::RenderCommandList* list);
  // The render scale the settings ask for now (the cvars and the window's size, gpu.h
  // WantedRenderScale; the screen's while a temporal upscaler is the active choice, UpscalerOwnsOutput),
  // read at every frame boundary; UpdatePath takes it once it has stood.
  void ReadRenderScale();
  // A temporal upscaler is the active choice, so its output (the screen's, the window's 16:9 area) is
  // the render scale: the upscaler the settings and this PC's answer make of the player's choice
  // (`wanted_`), except while DLSS waits for a restart (`restart_pending_`), when the path that runs
  // stays and so does its output.
  bool UpscalerOwnsOutput() const;
  // The output an upscaler has in this window: the screen's scale now (the pre-warm makes the contexts
  // a switch will ask for), `fallback` while no window size is known.
  Scale UpscalerOutputScale(Scale fallback) const;
  // DLSS's first-time work done in the background while the game runs some other way (temporal_backend.h
  // Prewarm): called at every frame boundary, one atomic read when there is nothing to do. It waits
  // for the guest's frame size and kPrewarmDelay after it was first known, so that the first seconds
  // of the game's own start-up are left alone, then issues one step at a time.
  void PrewarmDlss();
  void UpdateXeSSProbe();
  void AdoptStartPath();
  bool SwitchPath(plume::RenderCommandList* list, Upscaler to, UpscaleMode mode,
                  const BackendRequest* request, Scale output, const uint32_t guest[2]);
  void CancelStage(const char* why);
  // The guest's frame size: the last accepted anchor's, else the game's screen; false until known.
  // `quiet`: a poll (PrewarmDlss) that must not log the game's unset screen size as an error.
  bool GuestFrameSize(uint32_t out[2], bool quiet = false) const;
  // The context the path (`upscaler`, `mode`, images of the screen at `output`) needs for a guest
  // frame of `guest` pixels: the render size at the scene's scale for that mode and the output size
  // at the images of the screen's.
  BackendRequest RequestFor(Upscaler upscaler, UpscaleMode mode, const uint32_t guest[2],
                            Scale output) const;
  // What each DLSS mode would draw the scene at for an output of `output` (the same render sizes
  // RequestFor gives), for the backend's question which of them DLSS takes (AskModes).
  ModeSizes DlssModeSizes(const uint32_t guest[2], Scale output) const;
  // The DLSS mode the path is to have at `output`'s sizes `sizes` when the settings ask for `wanted`
  // (see "Changing the path": the mode itself, else the one that runs now, else the nearest that can
  // run). `*any` is false when no DLSS mode can run there. Logs, once for a change of the answer,
  // when `wanted` cannot run. A mode the backend does not know yet counts as able to run: its
  // context makes the check itself (temporal_dlss.cpp MakeContext) and the answer comes next frame.
  UpscaleMode ResolveDlssMode(UpscaleMode wanted, const ModeSizes& sizes, bool* any);
  // The jitter sequence's length for `ratio` (output over render): `from_runtime` is what the
  // upscaler's context says for its sizes (0: none), else 8 x ratio^2 rounded up; 1 to kMaxPhases.
  static uint32_t JitterPhases(double ratio, uint32_t from_runtime);
  void MakeRequest(BackendRequest* request) const;
  // Reads the DENOISER row and the debug switch, the effects that are on (denoiser_setting.h), what Streamline said about Ray Reconstruction (including that it failed), the room in video memory and
  // whether the guides are ready, and makes this frame's plan (rr_plan_); one log line each time the answer changes. Publishes the frame's snapshot for the pause menu's row.
  void UpdateDenoiserPlan();
  // The upscale's Ray Reconstruction guide pass (rr_guides.h): records it into `list` where it is wanted and the frame has what it reads. `kept` is the frame's kept depth and masks, `width` and
  // `height` the render size. Hands the guides (or their absence) to NoteRrGuides.
  void RecordRrGuides(plume::RenderCommandList* list, const TemporalMotion::Kept& kept, uint32_t width, uint32_t height);
  // At the frame boundary, with the Super Resolution request the frame asks for (`base`): asks the DLSS backend for the Ray Reconstruction companion context (the same sizes and mode) while
  // the plan wants it, keeps it, releases it after the hold, and logs when it is asked for, made and released.
  void ManageRrContext(const BackendRequest& base);
  void WarnOnRrMemoryPressure();
  // This frame's dispatch (rr::ChooseDispatch): the plan, a failure, this frame's guides, the context's readiness.
  rr::DispatchChoice ChooseRrDispatch() const;
  // After an upscale that recorded: what the frame was, for the census and the first-frame line. `used_rr`: the backend ran its companion.
  void NoteRrDispatch(const rr::DispatchChoice& choice, bool used_rr, uint32_t width, uint32_t height, uint32_t out_width, uint32_t out_height);
  // The debug levers of this file (mcla_gpu_upscaler_zero_jitter, mcla_gpu_upscaler_post_reads_output):
  // one log line for each change, at the frame boundary.
  void NoteLeverChanges();
  // The upscale of the anchor's frame: false when this frame is plain (the reason counted). A real
  // failure turns the upscaler off for the session.
  bool RecordUpscale(plume::RenderCommandList* list);
  // The first main view draw of an armed frame: the post chain's reads before the anchor get the
  // previous frame's upscaled picture when there is one that fits (see the header comment).
  void StandInForPostChain();
  // The product the anchor read as the scene colour in a frame it upscaled: the stand-in of the
  // next frames' post chains covers the last two (the game alternates a pair).
  void NoteSceneColor(const void* product, uint32_t page, uint64_t frame);
  // The reads the stand-in served before the anchor are counted, once for the frame.
  void CountPostStandIn();
  // The anchor did not upscale the frame: what the post chain was given goes, the tone map and
  // the rest read this frame's own product.
  void DropPostStandIn();
  void FailUpscaler(const std::string& why);
  void ReleaseUpscaler();
  void ClearStandIn();

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  HostPasses* passes_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  TextureCache* textures_ = nullptr;
  ResolveCache* resolve_ = nullptr;
  // The upscaler backends (each null in a build without its runtime): FidelityFX for FSR 3.1 and
  // FSR 4, Streamline for DLSS. Both are probed; the chosen one runs.
  std::unique_ptr<TemporalBackend> ffx_;
  std::unique_ptr<TemporalBackend> dlss_;
  std::unique_ptr<TemporalBackend> xess_;
#if defined(__APPLE__)
  std::unique_ptr<TemporalBackend> metalfx_;
  MetalAutoHardware metal_auto_hardware_;
  std::array<uint32_t, 6> metal_auto_key_{};
  uint32_t metal_auto_refresh_ = 0;
  UpscaleMode metal_auto_choice_ = UpscaleMode::kNativeAa;
  bool metal_auto_has_choice_ = false;
  metal_auto::Decision metal_auto_decision_;
  std::array<metal_auto::Candidate, 5> metal_auto_candidates_{};
  metal_auto::CorrectionHistory metal_auto_corrections_;
  metal_auto::FeedbackWindow metal_auto_window_;
  metal_frame_log::FeedbackInfo metal_auto_finished_frame_;
  uint64_t metal_auto_epoch_ = 0;
  uint64_t metal_auto_last_feedback_ = 0;
  struct MetalAutoCandidate {
    std::array<uint32_t, 6> key;
    metal_auto::Decision decision;
    std::array<metal_auto::Candidate, 5> candidates;
  };
  std::optional<MetalAutoCandidate> metal_auto_candidate_;
  std::optional<MetalAutoCandidate> metal_auto_correction_candidate_;
  void StageMetalAutoChoice(const MetalAutoCandidate& candidate);
  void QueueMetalAutoCorrection(const metal_auto::Decision& correction);
  bool PrioritizeMetalAutoCorrection();
  std::optional<bool> ExistingMetalAutoChoice(const std::array<uint32_t, 6>& key,
                                               UpscaleMode* mode);
  bool FinishMetalAutoChoice(bool targets_ready, bool backend_ready);
  bool RetargetMetalAuto(const std::function<bool(const std::function<bool()>&)>& commit,
                         const std::function<bool()>& targets, bool& attempted, bool& ready);
  bool BeginMetalAutoChoice(const std::array<uint32_t, 6>& key);
  metal_auto::Decision RestoreMetalAutoChoice(const metal_auto::CorrectionHistory::Key& key,
                                              metal_auto::Decision decision) const;
  std::optional<metal_auto::MeasuredGpu> ObserveMetalAutoSample(const metal_frame_log::FeedbackSample& sample);
  void InitializeMetalAutoChoice(Scale output, const uint32_t guest[2]);
  bool ChooseMetalAuto(Scale output, const uint32_t guest[2], UpscaleMode* mode);
#endif
  bool xess_probe_enabled_ = false;
  TemporalBackend* BackendFor(Upscaler upscaler) const {
#if defined(__APPLE__)
    if (upscaler == Upscaler::kMetalFx) return metalfx_.get();
#endif
    if (upscaler == Upscaler::kXeSS) return xess_.get();
    return upscaler == Upscaler::kDlss ? dlss_.get()
           : (upscaler == Upscaler::kFsr31 || upscaler == Upscaler::kFsr4) ? ffx_.get()
                                                                           : nullptr;
  }
  EdramTargets* edram_ = nullptr;
  UpscalerSettings settings_;
  // The path the frames follow: the upscaler (off when none runs) and the mode the scene was drawn
  // for. Changed only at a frame boundary (SwitchPath).
  Upscaler effective_ = Upscaler::kOff;
  // The path UpdatePath steers to: `wanted_` after DLSS's size rules, or `effective_` while a choice
  // waits for a restart. Equal to `effective_` once the path has settled; kOff until UpdatePath has
  // taken the start's path (UpscalerNext).
  Upscaler next_ = Upscaler::kOff;
  // What the settings ask for, with this PC's answer applied (an upscaler it cannot run is off;
  // see restart_pending_ for the one that can run from the next start).
  Upscaler wanted_ = Upscaler::kOff;
  UpscaleMode wanted_mode_ = UpscaleMode::kNativeAa;
  // The chosen upscaler can only run from the next start (DLSS in a Vulkan game started without it):
  // set by ReadUpscalerChoice, acted on by UpdatePath, which then wants the path that runs
  // (effective_ and mode_in_use_, the mode it was drawn for when DLSS was picked: they only change
  // in SwitchPath) instead of `wanted_`. `hold_reported_`: the log line for it was written.
  bool restart_pending_ = false;
  bool hold_reported_ = false;
  bool path_adopted_ = false;  // the start's path was taken (AdoptStartPath)
  Clock::time_point prewarm_wait_since_{};  // the guest's size was first known with a pre-warm armed
  static constexpr std::chrono::seconds kPrewarmDelay{5};
  // The new path whose context is being made while the old one runs.
  struct Stage {
    bool active = false;
    Upscaler upscaler = Upscaler::kOff;
    UpscaleMode mode = UpscaleMode::kNativeAa;
    Scale output;  // the images of the screen it was made for
    BackendRequest request;
  };
  Stage stage_;
  // A change is on: the settings ask for another path than the one running. When it was first seen,
  // for the log; where the scene's targets could not be made, when to try again.
  bool change_pending_ = false;
  Clock::time_point change_seen_{};
  Clock::time_point retry_after_{};
  // How long a change whose targets could not be made waits before it is tried again: it doubles
  // with each failure, up to kSwitchRetryMax, and starts again after a switch is made.
  std::chrono::seconds retry_delay_{3};
  upscale_modes::RetryKey retry_key_;  // the change retry_after_ and retry_delay_ are for
  bool switch_failure_logged_ = false;
  // The answer ResolveDlssMode last logged (the mode asked for, the mode it came to, the output),
  // 0 when the mode asked for runs: a line is written when it changes.
  uint64_t dlss_refusal_key_ = 0;
  // The render scale the settings ask for (ReadRenderScale): the scale, what it came from (for the
  // log), and when it last changed. A change is taken once it has stood for kScaleSettle.
  Scale render_wanted_ = Scale::None();
  RenderScaleChoice render_choice_;
  Clock::time_point render_wanted_since_{};
  bool render_invalid_logged_ = false;
  // ReadRenderScale's last answer to UpscalerOwnsOutput: a scale that moves with it is not a drag.
  bool render_upscaling_ = false;
  // `render_wanted_` moved with an upscaler going on or off: taken without kScaleSettle.
  bool render_wanted_at_once_ = false;
  static constexpr std::chrono::milliseconds kScaleSettle{400};
  // The line that says when the new path first ran, once: set by a switch to a path with an
  // upscaler, written by its first upscaled frame (`switch_asked_`: when the setting changed).
  bool switch_log_pending_ = false;
  Clock::time_point switch_asked_{};
  upscale_modes::ChoiceKey choice_key_;
  bool choice_reported_ = false;
  bool ready_reported_ = false;
  bool busy_reported_ = false;       // the backend's runtime is occupied (Busy), as last said
  HostImage output_;                 // the upscaler's output: R16G16B16A16_FLOAT, output size
  HostImage half_scene_;             // the anchor's half-size copy of the current output
  uint32_t last_render_size_[2] = {};  // of the last accepted frame
  uint32_t last_output_size_[2] = {};  // ... and what the upscaler made of it
  // The mode the scene is drawn for (the path's), whatever the setting says now. Native AA when no
  // upscaler runs (the scene is at the output's size).
  UpscaleMode mode_in_use_ = UpscaleMode::kNativeAa;
  bool request_made_ = false;        // a context was asked for and not released
  BackendRequest request_;
  // Ray Reconstruction: this frame's plan, the guide images the frame's guide pass handed over (NoteRrGuides) and the plan last logged.
  rr::Plan rr_plan_;
  rr::RawModes rr_raw_last_;               // The raw answer last logged
  rayregen::Planner regen_;                // AMD FSR Ray Regeneration's plan, context and modes
  uint32_t trigger_samples_ = 0;           // Main depth guest samples at the trigger when the temporal upscaler is off
  bool rr_raw_logged_ = false;
  const HostImage* rr_hit_[2] = {nullptr, nullptr};   // This frame's hit distance images (NoteRrHit)
  const HostImage* rr_bounce_hit_ = nullptr;          // This frame's bounce light hit distance image (NoteRrBounceHit)
  RrGuides* rr_pass_ = nullptr;  // the guide pass (SetRrGuidePass)
  MirrorView* mirror_view_ = nullptr;
  int32_t hud_mirror_[4] = {};
  CarFrame* car_frame_ = nullptr;  // SetCarFrame
  TemporalGuides rr_guides_;
  bool rr_guides_ready_ = false;
  bool rr_plan_logged_ = false;
  rr::Plan rr_plan_last_;
  // What Streamline and the files said, read again every 16 frames (UpdateDenoiserPlan), whether it was read, and the debug switch of the last plan.
  rr::Facts rr_facts_;
  bool rr_facts_valid_ = false;
  rr::DebugSwitch rr_debug_ = rr::DebugSwitch::kRow;
  rr::Denoiser rr_setting_ = rr::Denoiser::kAuto;  // the row as the last plan read it (RawFrame::row_auto)
  // The companion context. `rr_keeper_` holds it after the want stops; `rr_request_` is what it was asked for (the Super Resolution request with ray_reconstruction set);
  // `rr_context_asked_` it is asked for now; `rr_asked_at_` for the "made after" line; `rr_ready_reported_` that line was written. The room check's answer, when it is asked again
  rr::ContextKeeper rr_keeper_;
  BackendRequest rr_request_;
  bool rr_context_asked_ = false;
  Clock::time_point rr_asked_at_{};
  bool rr_ready_reported_ = false;
  Clock::time_point rr_room_until_{};
  bool rr_room_warned_ = false;
  bool rr_first_frame_logged_ = false;
  uint32_t rr_test_errors_ = 0;  // the debug lever's injected evaluation errors made so far (rr::kTestErrorFrames, once)
  int rr_test_lever_ = 0;        // what NoteLeverChanges last saw of mcla_gpu_dlss_rr_test
  bool rr_failed_logged_ = false;
  Clock::time_point off_since_{};
  bool stand_in_set_ = false;
  uint64_t last_dispatch_frame_ = ~uint64_t(0);
  // What the last upscaled frames set as the anchor's stand-in: the scene colour products replaced
  // (newest first; the game alternates two, NoteSceneColor), with the frame of each and its page,
  // and the output's scale (the output image is output_). The products are only compared.
  struct SceneColor {
    const void* product = nullptr;
    uint32_t page = 0;
    uint64_t frame = 0;
  };
  static constexpr size_t kSceneColorProducts = 2;
  // A product older than this many frames is not trusted any more (a frame in between that was
  // not upscaled, a size change): the pair's other buffer was last read two frames ago.
  static constexpr uint64_t kSceneColorMaxAge = 2;
  std::array<SceneColor, kSceneColorProducts> scene_colors_{};
  Scale scene_color_scale_ = Scale::None();
  // Per view: the stand-in's first served read was logged; frames in a row the stand-in was set and
  // nothing read it, and whether that was reported.
  std::array<bool, temporal::kViewCount> post_stand_in_reported_{};
  uint32_t post_unserved_run_ = 0;
  std::array<bool, temporal::kViewCount> post_unserved_reported_{};
  uint32_t upscale_misses_ = 0;      // armed frames in a row the upscaler did not take
  bool aa_hold_reported_ = false;
  std::array<bool, 4> plain_logged_{};

  // The log.
  Window window_;
  Clock::time_point window_start_{};
  Mode shown_mode_ = Mode::kCount;    // kCount: none shown yet
  Mode pending_mode_ = Mode::kCount;
  uint32_t pending_frames_ = 0;
  std::array<bool, size_t(AnchorStatus::kCount)> status_logged_{};
  uint32_t reset_lines_ = 0;
  // Per view: field of view (rad), near, far of the last line.
  double logged_lens_[temporal::kViewCount][3] = {};
  uint32_t lens_lines_ = 0;
};

}  // namespace mcla::gpu

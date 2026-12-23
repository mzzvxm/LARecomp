#pragma once
// ===========================================================================
// MCLA GPU renderer -- the guest's EDRAM render targets on the host
// ===========================================================================
// A draw names its targets
// only through registers: a range of EDRAM tiles seen with a pitch, a format
// and a sample count. One host texture stands for each such identity --
// (colour or depth, base tile, guest format with the _AS_ variants folded,
// pitch, samples) -- for the life of the renderer: the EDRAM keeps its
// contents across frames and so does the host (the photo mode reads what an
// earlier frame left, memory project_native_gfx_photo_capture). Identities
// never exchange contents (measured, 24.3).
//
// Size: width = the pitch; height = the largest any use asked for (rounded
// up to kHeightAlignment, at most kMaxExtent). A use that needs more rows
// recreates the texture and copies the old one into it whole -- colour as one
// subresource, MSAA included; depth as its depth and stencil planes (Plume's
// SubresourcePlane, a fork addition) -- so rows drawn earlier in the frame
// survive. The old texture and every framebuffer naming it are retired by the
// FrameRing's serial rule.
//
// A new texture is cleared whole before anything else touches it: D3D12
// requires a render target or depth buffer from a heap created without
// zeroing to be cleared, discarded or wholly copied first (debug layer id
// 1422); the EDRAM's own initial contents are undefined, and zeros stand for
// them. The clear binds a framebuffer: Get says so through
// *framebuffer_unset, and leaves none bound.
//
// Layout: each target remembers its last layout; Transition records a
// barrier only when it changes.
//
// Shader views: a resolve reads a target through bindless
// slots -- the colour or depth plane, and the stencil plane of a depth target
// (Plume's planeSlice, a fork addition) -- made on the first resolve that asks
// (SampleSlots) and remade when the texture is replaced by growth. Clears
// (ClearColor/ClearDepthStencil) are shared by the Scene's clear records and
// the clears a resolve does after its copy, with one value rule
// (EncodeColorClear).
//
// Ownership: the identities never exchange contents, and
// the census (24.3) found the guest never needs them to -- every change of
// configuration over another's tiles starts with a clear or an opaque full
// rect. That is watched, not assumed: per EDRAM tile (80x16 samples, the
// SDK's geometry) and per aspect of its 32-bit words -- the main bits (a
// colour word whole, or a depth word's depth24) and the stencil byte (the low
// 8 bits; a colour write writes it too) -- the identity that wrote it last.
// An access that replaces every texel of an aspect it touches takes it; one
// that may keep, blend or read what an aspect held, over tiles another
// identity wrote last, is counted and reported -- on the console it would
// see that identity's bytes, which the host does not carry over.
// The detector is conservative. It runs only
// with mcla_gpu_edram_aliasing, read at start: off, none of its work is done
// (no owners, no tile map, no notes, no query pool); its coverage checks
// only with mcla_gpu_coverage_queries as well.
//
// Reach of inherited bytes: whether inherited bytes leave the
// EDRAM. A write that keeps or blends another identity's tiles marks them
// (taint, per tile and aspect) until something takes them; a resolve whose
// source had another identity's tiles or marked ones is an inherited resolve,
// handed to the ResolveCache by its number (TakeInheritedResolves), which
// marks what it wrote and reports the readers of it through NoteReach.
//
// Threading: render thread only, after Initialize.
// ===========================================================================

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <plume_render_interface.h>

#include "key_guard.h"
#include "output_fallback.h"
#include "scale.h"
#include "side_views.h"
#include "texture_bytes.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class FrameRing;
struct RenderScaleChoice;

struct EdramKey {
  uint16_t base_tiles = 0;
  uint16_t pitch = 0;     // pixels
  uint8_t depth = 0;      // 1: depth/stencil target
  uint8_t format = 0;     // xenos Color/DepthRenderTargetFormat, _AS_ folded
  uint8_t samples = 1;
  // The layer: 0 for every identity but one case (EdramTargets::DepthLayer): the main view's depth
  // at 1x samples (a game made without MSAA) or at 4x (behind the pause menu and on the map), which
  // the game's UI phase may draw with too, is two host targets (the scene's, layer 0, and the UI's,
  // layer 1) while the scene is drawn at another scale than the UI. And a depth identity that a
  // side view class owns (side_views.h) but another pass of the game uses through a surface of
  // another size is a third host target, layer 2 (side_views::kForeignUseLayer: the night shadow's
  // pass shares the car reflections' depth).
  uint8_t reserved = 0;
  bool operator==(const EdramKey& o) const {
    return base_tiles == o.base_tiles && pitch == o.pitch && depth == o.depth &&
           format == o.format && samples == o.samples && reserved == o.reserved;
  }
};
// Compared and hashed field by field (KeyHash), so padding would not matter here; the guard keeps it so if a day a byte hash is
// used on it (the key is one 8-byte word: key_guard.h).
static_assert(key_guard::kNoPadding<EdramKey>, "EdramKey must have no padding (key_guard.h)");
static_assert(key_guard::AllMembersSet<EdramKey>(), "every EdramKey member needs a default initializer (key_guard.h)");

// The colour format a target is stored as: the _AS_ variants share the
// storage of their base format (24.12).
inline uint32_t FoldColorFormat(uint32_t color_format) {
  switch (color_format) {
    case 10: return 2;  // k_2_10_10_10_AS_10_10_10_10
    case 12: return 3;  // k_2_10_10_10_FLOAT_AS_16_16_16_16
    default: return color_format;
  }
}

// "colour k_8_8_8_8@224 pitch 160 4x", for logs.
std::string DescribeEdramKey(const EdramKey& key);

// What a colour clear stores in a target of (folded) `color_format` with
// RB_COLOR_INFO's `exp_bias` (IDB sub_824206A8): the colour times
// 2^bias; the host's SNORM 16-bit targets hold value/32; the _GAMMA targets,
// kept linear, saturated.
void EncodeColorClear(uint32_t color_format, int32_t exp_bias, const float color[4],
                      float out[4]);

// What an EDRAM access was, for the reports: plain values, kept
// while a tiled section waits for its tiles.
struct EdramEvent {
  enum class Kind : uint8_t { kDraw, kClear, kResolve };
  Kind kind = Kind::kDraw;
  // kDraw
  const char* draw_kind = "";  // static names
  const char* primitive = "";
  uint32_t count = 0;
  uint32_t blend = 0;       // colour target 0's RB_BLENDCONTROL
  uint32_t write_mask = 0;  // and its write mask
  uint32_t depth_control = 0;
  uint32_t color_control = 0;
  uint32_t stencil = 0;
  uint32_t stencil_bf = 0;
  uint32_t aa_mask = 0;
  plume::RenderRect scissor;
  uint64_t vs = 0;
  uint64_t ps = 0;
  // kResolve: the destination, and the ResolveCache's number for the copy
  // (0: none), handed back when the copy turns out inherited.
  uint32_t dest_page = 0;
  uint32_t dest_format = 0;
  uint32_t dest_width = 0;
  uint32_t dest_height = 0;
  uint32_t resolve = 0;
  // The coverage check of a draw whose takes rest on its extent
  // (EdramTargets::ReserveCoverageCheck), or 0xFFFFFFFF.
  uint32_t check = 0xFFFFFFFFu;
};

// One tile of a tiled section (BeginTiling sub_8241BE78): its
// rectangle in surface pixels (dev+12752) and the origin the GPU moves to the
// EDRAM's (dev+12992: x1 & ~31, y1 & ~31).
struct EdramTile {
  plume::RenderRect rect;
  int32_t origin_x = 0;
  int32_t origin_y = 0;
};

class EdramTargets {
  friend struct EdramFramebufferFailureTest;
  friend struct FrameLayerFailureTest;
  friend struct ResolveFramebufferFailureTest;
  friend struct EdramTargetFailureTest;
  friend struct HostOutputImageFailureTest;
  friend struct FrameGenerationSlotFailureTest;
 public:
  static constexpr uint32_t kHeightAlignment = 32;
  static constexpr uint32_t kMaxExtent = 8192;

  struct Target {
    EdramKey key;
    std::unique_ptr<plume::RenderTexture> texture;
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
    uint32_t width = 0;   // guest pixels (the host texture is scale.Edge(width))
    uint32_t height = 0;  // guest pixels
    Scale scale;          // host pixels per guest pixel, each way
    // Samples of the host texture: the guest's (key.samples), or, on an image of the screen the
    // guest multisamples, the host's samples for the screen (HostSamplesFor): the MSAA
    // level in force (msaa_level(): 1 for OFF and while an upscaler runs). That may be fewer than
    // the guest's: the game's own layout is always 2 samples, and its pause menu and map world
    // view 4, and both get the samples of the level. Fixed when it is made, like the scale;
    // SetMsaaLevel (or SetScales) makes the textures again with the new level between two frames.
    uint32_t host_samples = 1;
    // Whether the host's MSAA level applies to it: the guest multisamples it and its first use bound
    // it through a surface declared with the screen's size over 2^k (an image of the screen).
    // Decided when it is made; the level it has is HostSamplesAt(key, msaa_follows, level).
    bool msaa_follows = false;
    // The side view class the identity belongs to (side_views.h), decided when it is made from its
    // key and the declared size of the surface of its first use: its scale and host samples are the
    // class's then (EdramTargets::side_scales), not the screen's rule; a resolve of it makes a product
    // that is read at its own scale (ResolveCache::Product::own_scale).
    SideView side_view = SideView::kNone;
    // The last declared size (D3DSurface SizeBits) seen binding it that
    // agreed with its scale or was reported (NoteDeclaredScale).
    uint32_t declared_size_bits = 0;
    // The declared size of the use that made it (0: unknown): whether it is an image of the screen
    // is what a change of the render scale asks again (SetScales).
    uint32_t creation_size_bits = 0;
    uint32_t generation = 0;  // bumped when the texture is replaced
    plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
    uint64_t last_frame = 0;
    // The frames the identity was drawn into (NoteDrawn, the Scene's frame
    // serial): the last one, and how many consecutive frames end in it.
    uint64_t drawn_frame = 0;
    uint32_t drawn_run = 0;
    // Shader views (SampleSlots), valid for texture generation `views_generation`.
    std::unique_ptr<plume::RenderTextureView> sample_view;
    std::unique_ptr<plume::RenderTextureView> stencil_view;
    uint32_t sample_slot = 0xFFFFFFFFu;
    uint32_t stencil_slot = 0xFFFFFFFFu;
    uint32_t views_generation = 0;
    // Ownership: this identity's index in the tile map
    // (kNoOwner: none left), the tile columns of one row of its tiles (64 bpp
    // texels count two), and per aspect what the last accesses found at a map
    // epoch -- the pixels whose tiles were all its own, and the pixels a read
    // already counted.
    uint16_t owner = 0xFFFF;
    uint32_t pitch_tiles = 0;
    uint32_t columns_per_texel = 1;
    uint32_t own_epoch[2] = {};
    plume::RenderRect own_rect[2];
    uint32_t read_epoch[2] = {};
    plume::RenderRect read_rect[2];
  };

  // The aspects of an EDRAM word: kMain, the colour word whole or
  // a depth word's depth24; kStencil, the low byte -- a depth word's stencil,
  // part of a colour word.
  enum Aspect : uint32_t { kMain = 0, kStencil = 1, kAspectCount = 2 };
  // How an access treats what an aspect held: kTake replaces it in every texel
  // it touches (a clear, an opaque rect that nothing can reject); kDepend
  // writes but may keep or blend it; kRead only reads it (a resolve's source,
  // a depth or stencil test). A colour access treats both aspects alike.
  enum class Access : uint8_t { kNone, kTake, kDepend, kRead };
  struct Accesses {
    Access aspect[kAspectCount] = {Access::kNone, Access::kNone};
    bool operator==(const Accesses& o) const {
      return aspect[kMain] == o.aspect[kMain] && aspect[kStencil] == o.aspect[kStencil];
    }
  };

  EdramTargets() = default;
  ~EdramTargets();
  EdramTargets(const EdramTargets&) = delete;
  EdramTargets& operator=(const EdramTargets&) = delete;

  // `scale`: the internal resolution scale chosen at start (render_scale.h).
  void Initialize(Device& device, FrameRing& frames, BindlessHeap& heap,
                  const RenderScaleChoice& scale);
  // The GPU must be idle and the FrameRing drained.
  void Shutdown();

  // `slot`'s previous frame is complete: its coverage checks are read, then
  // its query pool is reset in `list` (outside any render pass).
  void BeginFrame(plume::RenderCommandList* list, uint32_t slot);

  // The detector (mcla_gpu_edram_aliasing) and its coverage checks
  // (mcla_gpu_coverage_queries, on a device that counts samples exactly).
  // Callers do no ownership work at all while aliasing() is false.
  bool aliasing() const { return aliasing_; }
  // The internal resolution scale (chosen at start, render_scale.h; SetScales moves it while the
  // game runs) and the rule a target gets it by. A target is an image of the screen when the surface
  // that binds it in a use -- RT0, or the depth surface when there is no RT0:
  // the one whose header gives RB_SURFACE_INFO its pitch -- was declared by
  // the game with the screen's size divided by 2^k, k from 0 to
  // kMaxScreenShift (1280x720, 640x360, 320x180, 160x90): the scene, the UI
  // and the post-processing the engine sizes from the screen. Those are made
  // at the internal scale; every other target -- luminance, shadow,
  // reflection, impostors, noise, the rain's particle state, the vinyl -- at
  // the guest's size, except the side views (side_views.h: the shadow cascades, the environment map
  // and the road reflection), which are made at the scale of their class (side_scales). The screen is
  // the game's own (grcDevice's width and height, read on first use). A target keeps the scale it was
  // made at until SetScales (or SetSideScales) moves every target it applies to at once (a live
  // change of the render scale, or of the scene's, or of a side view's): a use whose surface
  // classifies otherwise is counted and reported once per identity (NoteDeclaredScale).
  static constexpr uint32_t kMaxScreenShift = 3;
  Scale resolution_scale() const { return resolution_scale_; }
  void RecordOutputFailure(output_fallback::Kind kind) const;
  // The scale a target bound through a surface declared with `size_bits`
  // (D3DSurface+0x24: width - 1 in bits 31..18, height - 1 in bits 17..3)
  // gets; 0 = unknown (no surface, or its header unreadable), which is the
  // guest's size, counted.
  Scale ScaleForDeclared(uint32_t size_bits);
  // Whether a surface declared with `size_bits` holds an image of the screen
  // (the screen >> k, k up to kMaxScreenShift), whatever the scale; false
  // when unknown.
  bool IsScreenImage(uint32_t size_bits);
  // The host MSAA level in force: the samples every image of the screen the guest multisamples has
  // on the host. 1 (mcla_gpu_msaa off, and while an upscaler runs), 2 (the console's), 4 or 8,
  // within what the device supports. The game itself always runs its own 2 sample layout (the
  // native renderer never turns its MSAA switch off, hooks/graphics.cpp), so this is the host's
  // choice alone and may be fewer than the guest's. Chosen at start (Initialize reads the
  // setting, DecideScene gives it up for an upscaler that runs from the start); SetMsaaLevel moves
  // it while the game runs, MsaaLevel::BeginFrame decides when.
  uint32_t msaa_level() const { return msaa_level_; }
  // The samples a target of `key` has when it is multisampled by the guest and `follows` the host's
  // MSAA level (an image of the screen) and the level in force is `level`; every other target keeps
  // the guest's.
  static uint32_t HostSamplesAt(const EdramKey& key, bool follows, uint32_t level) {
    return follows ? level : key.samples;
  }
  // Whether a new target of `key` bound through a surface declared with `size_bits` takes the
  // host's MSAA level: the guest multisamples it and it is an image of the screen.
  bool FollowsMsaaLevel(const EdramKey& key, uint32_t size_bits) {
    return key.samples > 1 && IsScreenImage(size_bits);
  }
  // Samples a new target of `key` bound through a surface declared with
  // `size_bits` gets on the host: its side view class's at the class's scale (side_views.h), else the
  // level in force when the guest multisamples it and it is an image of the screen, else the guest's.
  uint32_t HostSamplesFor(const EdramKey& key, uint32_t size_bits);
  // Whether `key`'s target takes the host's MSAA level: its own answer when it exists, otherwise
  // FollowsMsaaLevel's. A pipeline of such a draw is made again at the new level's sample count
  // (Pipelines::PrebuildForLevel).
  bool HostSamplesFollowLevel(const EdramKey& key, uint32_t size_bits) {
    const auto it = targets_.find(key);
    return it != targets_.end() ? it->second->msaa_follows : FollowsMsaaLevel(key, size_bits);
  }
  // mcla_gpu_msaa as it reads now. `level`: 1 (off, or "1"), 2, 4 or 8 (the setting's, not yet
  // limited by the device); 2 for a value that is none of them (what the start used then).
  // `off`: the player turned MSAA off, which is host level 1 over the game's own 2 sample layout.
  // `invalid`: not off, not 1, 2, 4, 8 (also with "4x").
  struct MsaaSetting {
    std::string text;
    uint32_t level = 2;
    bool off = false;
    bool invalid = false;
  };
  static MsaaSetting ReadMsaaSetting();
  // `wanted` (1, 2, 4 or 8) or the next lower level the device can do for every format an image of
  // the screen is stored as (1 always works).
  uint32_t SupportedMsaaLevel(uint32_t wanted) const { return LevelWithin(msaa_supported_, wanted); }
  // The sample counts (bits 2, 4, 8) the device can do for every format an image of the screen is
  // stored as, and the same rule as SupportedMsaaLevel for such a mask. Static so that the pipeline
  // prebuild (pipeline_prebuild.h), which has a device and no EDRAM, makes pipelines for the level
  // the game would start with.
  static uint32_t SupportedScreenSamples(plume::RenderDevice* device);
  static uint32_t LevelWithin(uint32_t supported_samples, uint32_t wanted);
  // The host samples of `key`'s target: its own when it exists, otherwise
  // HostSamplesFor.
  uint32_t HostSamplesOf(const EdramKey& key, uint32_t size_bits) {
    const auto it = targets_.find(key);
    return it != targets_.end() ? it->second->host_samples : HostSamplesFor(key, size_bits);
  }
  // The scale of `key`'s target: its own when it exists, otherwise the one
  // ScaleForUse gives `key` and `size_bits`.
  Scale ScaleOf(const EdramKey& key, uint32_t size_bits) {
    const auto it = targets_.find(key);
    return it != targets_.end() ? it->second->scale : ScaleForUse(key, size_bits);
  }
  // The scale a new target of `key` bound through a surface declared with `size_bits` gets: its
  // side view class's (side_views.h; the one in force, side_scales) when it is a member of one, else
  // ScaleForDeclared's, except that the scene's identities (IsSceneKey) take the scene's scale when
  // it is not the images of the screen's.
  Scale ScaleForUse(const EdramKey& key, uint32_t size_bits);

  // --- the side views: the shadow cascades, the environment map, the road reflection ---
  // (side_views.h). The scale each class is made at now: what the settings asked for the last time
  // they stood still (UpdateSideViews, at every frame boundary), or less when a member could not be
  // made (Get falls back one whole scale and the rest follow at the next boundary).
  const SideScales& side_scales() const { return side_scales_; }
  // Every class moves to `scales` at once: the members that exist are made again at the new scale
  // and host samples (the same all-or-nothing step as SetScales, with the same rules for `list`),
  // and a resolve into a product from them makes the product again at that scale
  // (ResolveCache::Activate). True when the scales are the wanted ones afterwards, also when they
  // already were; false when a texture could not be made (video memory): nothing was changed and
  // the caller may try again later. UpdateSideViews is the caller of it while the game runs.
  bool SetSideScales(const SideScales& scales, plume::RenderCommandList* list) {
    return Retarget({.side = scales}, list);
  }

  // --- the scales change while the game runs ---
  // The images of the screen move to `output` and the 3D scene to `scene` (temporal.cpp SwitchPath:
  // the render scale, or the upscaler and its mode, changed). Only between two guest frames, with
  // `list` the frame's open list outside a render pass and no draw recorded in it yet. Every target
  // that exists and whose scale changes is made again at its new one: the scene's identities
  // (IsSceneKey) at `scene`, an image of the screen -- a target whose first use bound it through a
  // surface declared with the screen's size over 2^k (IsScreenImage) -- at `output`, any other at the
  // guest's size. Each is a new texture, cleared as a new target's is, recorded into `list`; the old
  // one, its framebuffers and views are retired behind the frames that may use them; a target
  // released for want of memory only takes the scale and the next Get makes it. What is made from
  // the targets follows by itself: a draw's scale is its target's (ScaleOf), a resolve product is
  // made again when a resolve arrives at another scale (ResolveCache::Activate), a read across
  // scales takes a reduced copy or the product as it is, and the memos of the Scene are dropped
  // (change_serial). True when the scales are the wanted ones afterwards, also when they already
  // were. False when a texture could not be made (a 3x render scale is 4K: it can fail on a card
  // with little memory): nothing was changed, the new textures made so far are freed, and the caller
  // keeps what it had and may try again later.
  bool SetScales(Scale output, Scale scene, plume::RenderCommandList* list);
  // The host MSAA level becomes `level` (1, 2, 4 or 8, one SupportedMsaaLevel gave): every target
  // that takes it (msaa_follows) is made again with the new sample count, the same all-or-nothing
  // step as SetScales, with the same rules for `list`, the retired textures and the memos (a draw's
  // host samples are its target's, HostSamplesOf; the pipeline for the new sample count is the
  // caller's to have made ahead, Pipelines::PrebuildForLevel; a resolve reads the target's own
  // samples, which may be fewer than the guest's). True when the level is the wanted one
  // afterwards, also when it already was; false when a texture could not be made (8 samples at a
  // large render scale): nothing was changed. A level of 1 makes the textures smaller, so it
  // cannot fail for want of memory except through the moment both sets are alive.
  bool SetMsaaLevel(uint32_t level, plume::RenderCommandList* list);

  // --- the scene at its own scale (upscale_sizes.h SolveUpscaleSize) ---
  // While a temporal upscaler works on the 3D scene the scene's identities -- the main view's
  // colour and depth, 1x or 2x samples in play and 4x behind the pause menu and on the map
  // (temporal_identities.h) -- are made at SceneScale(): the images of the screen's scale over the
  // mode's ratio. Everything else keeps its scale, so the post chain, the tone map and the UI (the
  // pause menu's too: its 4x colour target and its depth layer) stay at the output's size. Decided on
  // first use from the upscaler as the start found it (gpu.h GetStartUpscale); SetSceneScale moves it
  // afterwards, between two guest frames.
  Scale SceneScale() {
    DecideScene();
    return scene_scale_;
  }
  // The scene's scale becomes `scale`, the images of the screen staying where they are: SetScales.
  bool SetSceneScale(Scale scale, plume::RenderCommandList* list) {
    return SetScales(resolution_scale_, scale, list);
  }
  // The game's screen size in guest pixels (grcDevice's width and height, read on first use): false
  // until the game has set it. The size the main view and the images of the screen are made from.
  // `quiet`: a caller that only asks whether it is known yet (a poll every frame) does not make the
  // "not set yet" error the first read of an unset size logs.
  bool GuestScreen(uint32_t* width, uint32_t* height, bool quiet = false) {
    return ScreenSize(width, height, quiet);
  }
  // The scene is drawn at another scale than the images of the screen.
  bool SceneApart() {
    DecideScene();
    return scene_scale_ != resolution_scale_;
  }
  // The main view's colour (at the play or the pause samples), or its depth in layer 0.
  static bool IsSceneKey(const EdramKey& key);
  // The layer of the depth key `depth` as a use names it. The main view's depth at 1x samples (a
  // game made without MSAA: the native renderer no longer does, the game always draws its 2 sample
  // layout, so this is a case for the identities' sake only) has the very key the UI phase draws
  // with (a 1x depth at the same tile and pitch, with colour k_8_8_8_8 or on its own for its
  // stencil masks), and so may the one at 4x samples, the pause view's: its UI pass draws into a
  // 4x k_8_8_8_8 colour target and the 4x group holds one depth. So while the scene is drawn at
  // another scale the two are told apart: a use
  // with a colour target is the scene's when that colour is the main view's; a use with none (a
  // depth-only draw or clear, a depth resolve) is the scene's until the frame's anchor draw or
  // composite marker (SetScenePhase). 0 (the scene's, and always while the scene is not apart) or
  // 1 (the UI's, an image of the screen: made at its scale). `color0`: the use's colour 0 or null.
  // CHECK: that the pause view's UI pass uses the 4x depth key (then it is the layer 1 target the
  // "made at" lines list) and nothing in it reads what the world left in that depth.
  // `size_bits`: the declared size of the surface the use binds it through (SizeBits, 0 when it is
  // not known). A depth that names a side view class's identity but is declared another size is
  // another pass's use of the same tiles (side_views::ForeignUse, ONE IDENTITY, TWO USES): layer
  // side_views::kForeignUseLayer, a host target of its own, so that its colour and depth are one
  // scale. Every place that makes the depth key of a use passes the size it classifies by.
  uint8_t DepthLayer(const EdramKey& depth, const EdramKey* color0, uint32_t size_bits = 0);
  bool scene_phase() const { return scene_phase_; }
  // Before these are known, DrawScale can discover the screen or choose the
  // startup scene scale and MSAA level. Let those reads run on every draw.
  bool DrawTargetMemoReady() const { return scene_decided_ && screen_width_ != 0; }
  // The frame's scene phase: open from a guest frame's start, closed by the anchor draw and by the
  // composite marker (Scene), reopened by the guest's present. Moving it changes what a depth-only
  // use means, so what was memoized from the targets is dropped.
  void SetScenePhase(bool open) {
    if (scene_phase_ == open) {
      return;
    }
    scene_phase_ = open;
    if (scene_decided_ && scene_scale_ != resolution_scale_) {
      ++change_serial_;
    }
  }
  // A use of `target` through a surface declared with `size_bits`: when that
  // size classifies at another scale than the target was made at, counted and
  // reported once per identity (the target keeps its scale).
  void NoteDeclaredScale(Target& target, uint32_t size_bits) {
    if (size_bits != 0 && size_bits != target.declared_size_bits) {
      CheckDeclaredScale(target, size_bits);
    }
  }
  // A rectangle in guest pixels, in a target's host pixels: every edge by
  // Scale::Edge, so rectangles that share an edge share it on the host.
  static int32_t ScaledEdge(int32_t guest, Scale scale) {
    return guest >= 0 ? int32_t(scale.Edge(uint32_t(guest)))
                      : -int32_t(scale.Edge(uint32_t(-int64_t(guest))));
  }
  static plume::RenderRect ScaledRect(const plume::RenderRect& guest, Scale scale) {
    return plume::RenderRect(ScaledEdge(guest.left, scale), ScaledEdge(guest.top, scale),
                             ScaledEdge(guest.right, scale), ScaledEdge(guest.bottom, scale));
  }
  bool coverage_queries() const { return coverage_; }

  // The target of `key`, at least `height` rows tall: created (and cleared)
  // at `scale` -- the use's, from ScaleOf -- or grown with its contents
  // copied -- recorded into `list`, which must not be inside a render pass the
  // caller still needs: when anything is recorded *framebuffer_unset is set
  // and no framebuffer is left bound. An existing target keeps its own scale.
  // Null when the host cannot make it (logged once per identity).
  // `size_bits`: the declared size the use's scale came from (0: none), for
  // the report of what each identity became.
  Target* Get(const EdramKey& key, uint32_t height, Scale scale, uint32_t size_bits,
              plume::RenderCommandList* list, bool* framebuffer_unset);

  // The target of `key` if it exists (nothing is created).
  Target* Find(const EdramKey& key) {
    const auto it = targets_.find(key);
    return it == targets_.end() ? nullptr : it->second.get();
  }
  const Target* Find(const EdramKey& key) const {
    const auto it = targets_.find(key);
    return it == targets_.end() ? nullptr : it->second.get();
  }

  // The video memory budget's calls (vram_budget.h); render thread, at the
  // start of a frame. Trim releases the host textures of the targets that no
  // draw, clear or resolve has used for `idle_frames` frames (Get is the one
  // way in for all three), the longest idle first, until about `bytes` are
  // released or `max_items` targets are. Not while the aliasing detector is on:
  // it follows what each identity wrote. The target stays as a record with
  // height 0 and no texture; the next Get makes the texture again, cleared as a
  // new target's is.
  TrimResult Trim(uint64_t idle_frames, uint64_t bytes, uint32_t max_items);
  // Host bytes of the targets' textures.
  uint64_t HeldBytes() const;

  // A draw into `target` in frame `frame` (the Scene's serial, counted up once
  // per frame): the run of consecutive frames it was drawn into grows by one
  // for the first draw of a frame, and starts again after a frame without any.
  static void NoteDrawn(Target& target, uint64_t frame) {
    if (target.drawn_frame == frame) {
      return;
    }
    target.drawn_run = target.drawn_frame + 1 == frame ? target.drawn_run + 1 : 1;
    target.drawn_frame = frame;
  }
  // The same for the identity `key`, when its target exists.
  void NoteDrawn(const EdramKey& key, uint64_t frame) {
    const auto it = targets_.find(key);
    if (it != targets_.end()) {
      NoteDrawn(*it->second, frame);
    }
  }
  // Whether the target of `key` exists and was drawn into in each of the last
  // `frames` frames before `frame`, or up to it (this frame's first draw may
  // be the one asking).
  bool DrawnEveryFrame(const EdramKey& key, uint64_t frame, uint32_t frames) const {
    const Target* target = Find(key);
    return target && target->drawn_run >= frames && target->drawn_frame + 1 >= frame;
  }

  // Records a barrier moving `target` to `layout` when it is elsewhere.
  void Transition(plume::RenderCommandList* list, Target& target,
                  plume::RenderTextureLayout layout);

  // The source of a direct texture copy transitions to COPY_SOURCE and back to SHADER_READ.
  void NoteCopyBarriers() { stats_.barriers += 2; }

  // The bindless slots of `target`'s shader views: the colour or depth plane,
  // and (depth targets) the stencil plane; made on first use. False when a
  // view or a slot cannot be had (logged).
  bool SampleSlots(Target& target, uint32_t* sample_slot, uint32_t* stencil_slot);

  // Clears `rect` (clipped to the target) of a colour target to `value`
  // (already encoded, EncodeColorClear), or of a depth target's depth and/or
  // stencil; moves it to its write layout and binds a framebuffer of it alone,
  // which it returns (the caller's binding state); null on failure.
  plume::RenderFramebuffer* ClearColor(plume::RenderCommandList* list, Target& target,
                                       plume::RenderRect rect, const float value[4]);
  plume::RenderFramebuffer* ClearDepthStencil(plume::RenderCommandList* list, Target& target,
                                              plume::RenderRect rect, bool depth, bool stencil,
                                              float z, uint32_t stencil_value);

  // The framebuffer of `color_count` colour targets (slots 0..n-1) and an
  // optional depth target, created on first use. Null on failure (logged).
  // `extras`: host images that are no EDRAM identity (the G-buffer's planes, gbuffer.h), attached as the colour slots after the last
  // EDRAM one (slot `color_count` for extras[0], and so on; together with the colours at most kMaxExtraColors, the pipeline key's four
  // slots); `extras_generation` changes whenever one of their textures is replaced (the key holds the textures and it). The renderer
  // asks RetireFramebuffersWithExtra before it releases one. With `color_count` 0 and no depth the framebuffer is the extras' alone (the
  // G-buffer clears its planes through it).
  static constexpr uint32_t kMaxExtraColors = 4;
  plume::RenderFramebuffer* Framebuffer(Target* const* colors, uint32_t color_count, Target* depth,
                                        const plume::RenderTexture* const* extras, uint32_t extra_count,
                                        uint32_t extras_generation);
  // The same with at most one extra image.
  plume::RenderFramebuffer* Framebuffer(Target* const* colors, uint32_t color_count,
                                        Target* depth, const plume::RenderTexture* extra = nullptr,
                                        uint32_t extra_generation = 0) {
    return Framebuffer(colors, color_count, depth, extra ? &extra : nullptr, extra ? 1u : 0u,
                       extra ? extra_generation : 0u);
  }
  // The framebuffers that name `extra` as one of their extra colour images go (after the lists that still use them), and
  // change_serial moves, so that the Scene's memo of the last draw's framebuffer is dropped.
  void RetireFramebuffersWithExtra(const plume::RenderTexture* extra);
  // Shutdown only (the GPU idle, the FrameRing drained): the same framebuffers die at once, before `extra` and before the targets' textures do.
  // Retired there instead, they wait in the FrameRing until its last drain, which comes after Shutdown() freed the depth texture that each one's
  // depth view still names (Plume's Vulkan view reads its texture when it dies).
  void DestroyFramebuffersWithExtra(const plume::RenderTexture* extra);

  // True when `access` of `target` to the tiles of `pixels` is known to
  // change and report nothing at this map epoch, aspect by aspect (cheap: the
  // caller then skips NoteAccess). `reads_only`: every aspect accessed is
  // kRead (what is known to be read already counts).
  bool Settled(const Target& target, const plume::RenderRect& pixels, Aspect aspect,
               bool reads_only) const {
    if (tiling_) {
      return false;  // the section's accesses wait for their tiles
    }
    if (target.own_epoch[aspect] == epoch_ && Inside(pixels, target.own_rect[aspect])) {
      return true;
    }
    return reads_only && target.read_epoch[aspect] == epoch_ &&
           Inside(pixels, target.read_rect[aspect]);
  }
  bool Settled(const Target& target, const plume::RenderRect& pixels,
               const Accesses& access) const {
    for (uint32_t a = 0; a < kAspectCount; ++a) {
      if (access.aspect[a] != Access::kNone &&
          !Settled(target, pixels, Aspect(a), access.aspect[a] == Access::kRead)) {
        return false;
      }
    }
    return true;
  }
  // True when `aspect` (every aspect `access` touches) is `target`'s own,
  // unmarked, in every tile of `pixels` at this map epoch. A resolve, and the
  // depth target of a draw with colour outputs, ask this instead of Settled:
  // a read already counted is still a copy or a test of inherited bytes, whose
  // result has to be marked again (reach).
  bool SettledClean(const Target& target, const plume::RenderRect& pixels,
                    Aspect aspect) const {
    return !tiling_ && target.own_epoch[aspect] == epoch_ &&
           Inside(pixels, target.own_rect[aspect]);
  }
  bool SettledClean(const Target& target, const plume::RenderRect& pixels,
                    const Accesses& access) const {
    for (uint32_t a = 0; a < kAspectCount; ++a) {
      if (access.aspect[a] != Access::kNone && !SettledClean(target, pixels, Aspect(a))) {
        return false;
      }
    }
    return true;
  }
  // Notes an access in the tile map -- inside a tiled section,
  // keeps it for EndTiling. kTake and kDepend make the aspect `target`'s; a
  // kDepend or kRead that met an aspect another identity wrote last is counted
  // and, the first time for a pair (16 at most), reported with `event`.
  // `outputs` (a draw's colour targets, noted before its depth target): when
  // this access met another identity's bytes or marked ones -- a depth or
  // stencil test over them -- what the draw writes depends on them, and the
  // outputs' tiles inside `pixels` are marked (reach).
  void Note(Target& target, const plume::RenderRect& pixels, const Accesses& access,
            const EdramEvent& event, Target* const* outputs = nullptr,
            uint32_t output_count = 0);
  // Predicated tiling: the guest emits each draw once and
  // the GPU runs the section once per tile, the tile's rectangle moved to the
  // EDRAM's origin -- the host draws it once at full size. Inside a section
  // the accesses wait; EndTiling notes them tile by tile, in the console's
  // order, each cut by the tile and moved by its origin.
  void BeginTiling();
  void EndTiling(const EdramTile* tiles, uint32_t count);
  // Changes whenever a Note could find something else (the map's epoch, or
  // what a tiled section keeps): an access equal to the last one, with the
  // serial unchanged, changes and reports nothing.
  uint64_t serial() const {
    return tiling_ ? (uint64_t(1) << 63) | uint64_t(pending_.size()) : uint64_t(epoch_);
  }

  // Reach. The numbers (EdramEvent::resolve) of the resolves
  // found inherited since the last call: right after their Note, or at the
  // EndTiling of their section. The ResolveCache takes them.
  bool has_inherited_resolves() const { return !inherited_resolves_.empty(); }
  void TakeInheritedResolves(std::vector<uint32_t>* out) {
    out->clear();
    out->swap(inherited_resolves_);
  }
  // A reader of what an inherited resolve wrote: a fetch served by its
  // product, a texture decoded from its pages of the resolve memory, a lock
  // that hands them to the CPU. Counted; logged once per (kind, id), the
  // first 16, with describe()'s text.
  enum class Reach : uint8_t { kFetch, kDecode, kLock, kCount };
  void NoteReach(Reach kind, uint64_t id, const std::function<std::string()>& describe);
  // mcla_gpu_edram_capture: `request` asks for a RenderDoc capture of the next
  // frame (FrameCapture::Request). Called, for the kinds the cvar's bits pick,
  // on the first report of a pair and on the first reach of each kind, 4
  // times at most.
  static constexpr uint32_t kCaptureWritePair = 1;  // a write kept another identity's bytes
  static constexpr uint32_t kCaptureReadPair = 2;   // a read met them
  static constexpr uint32_t kCaptureReach = 4;      // a reader of inherited bytes
  void SetCaptureRequest(std::function<void()> request) { request_capture_ = std::move(request); }

  // Coverage checks. An access noted kTake because a draw is
  // taken to reach every sample of its rectangle -- one rect, or a quad of two
  // triangles -- is checked: an occlusion query around the draw counts the
  // samples it wrote, and once the frame's slot comes back a count under the
  // rectangle's, for a take that took another identity's tiles, is reported.
  // With no check to be had (no exact occlusion queries, or none left this
  // frame) the caller notes the draw kDepend: it may report too much, never
  // too little. With the checks off (mcla_gpu_coverage_queries) such a take
  // goes unchecked, listed once per pair. The check goes in the draw's
  // EdramEvent; Begin and End wrap its recording, the framebuffer bound.
  static constexpr uint32_t kNoCheck = 0xFFFFFFFFu;
  uint32_t ReserveCoverageCheck();
  // What the checked draw was, for the report.
  void DescribeCoverageCheck(uint32_t check, const EdramEvent& event);
  void BeginCoverageCheck(plume::RenderCommandList* list, uint32_t check,
                          uint64_t expected_samples);
  void EndCoverageCheck(plume::RenderCommandList* list, uint32_t check);

  size_t size() const { return targets_.size(); }
  std::string TakeSummary();

  // Changes whenever a Target* or a framebuffer handed out before may be
  // stale: a target created or its texture replaced (growth), framebuffers
  // retired (the Scene's memo of the last draw's targets).
  uint64_t change_serial() const { return change_serial_; }

 private:
  struct KeyHash {
    size_t operator()(const EdramKey& k) const;
  };
  struct FramebufferKey {
    const Target* targets[5] = {};  // colour 0..3, depth
    const plume::RenderTexture* extras[3] = {};  // the G-buffer's planes after the colours (extra_count of them), or none
    uint32_t generations[5] = {};
    uint32_t color_count = 0;
    uint32_t extra_count = 0;
    uint32_t extra_generation = 0;
    uint32_t reserved[2] = {};  // no padding: the key is hashed as bytes
    bool operator==(const FramebufferKey& o) const;
    bool HasExtra(const plume::RenderTexture* extra) const {
      for (uint32_t i = 0; i < extra_count && i < 3; ++i) {
        if (extras[i] == extra) return true;
      }
      return false;
    }
  };
  struct FramebufferKeyHash {
    size_t operator()(const FramebufferKey& k) const;
  };

  static constexpr uint16_t kNoOwner = 0xFFFF;
  static constexpr uint32_t kTileCount = 2048;  // xenos::kEdramTileCount
  static constexpr uint32_t kReportedPairs = 16;
  static bool Inside(const plume::RenderRect& a, const plume::RenderRect& b) {
    return a.left >= b.left && a.top >= b.top && a.right <= b.right && a.bottom <= b.bottom;
  }

  struct Inheritance {
    uint32_t tiles = 0;              // aspect-tiles another identity wrote last that the access met
    const EdramKey* from = nullptr;  // that identity, when the pair is reported for the first time
    Aspect aspect = kMain;           // where `from` was met
    uint32_t tainted = 0;            // aspect-tiles of its own, marked, that it read or kept
    bool tainted_new = false;        // ... read, by a target not reported for that yet
    uint32_t taken = 0;                    // aspect-tiles of another identity a kTake took
    uint16_t taken_owner = 0xFFFF;         // the first of them
    const EdramKey* taken_from = nullptr;  // that identity, when the take pair is new (32 at most)
  };
  struct CoverageCheck {
    uint64_t expected = 0;      // samples of the rectangle, set when the draw is recorded
    bool recorded = false;
    uint32_t taken = 0;         // aspect-tiles of other identities its takes took
    uint16_t taken_owner = 0xFFFF;
    uint16_t target = 0xFFFF;   // the identity that took them
    EdramEvent event;
  };
  struct Pending {
    Target* target = nullptr;
    plume::RenderRect rect;
    Accesses access;
    EdramEvent event;
    Target* outputs[4] = {};
    uint32_t output_count = 0;
  };

  bool Create(Target& target, uint32_t height);
  // Whether a surface declared with `size_bits` is an image of the screen (IsScreenImage), asked
  // without counting or logging: a target made earlier is classified again when the scale changes.
  bool ClassifiesAsScreenImage(uint32_t size_bits);
  // The scale `target` has when the images of the screen are at `output`, the 3D scene at `scene` and
  // the side view classes at `side`.
  Scale ScaleAfter(const Target& target, Scale output, Scale scene, const SideScales& side);
  // The host samples `target` has made at `scale` when the host MSAA level is `level`: its class's
  // (side_views.h) for a side view, else the level's for an image of the screen the guest
  // multisamples, else the guest's.
  uint32_t SamplesAfter(const Target& target, Scale scale, uint32_t level) const;
  // SetScales, SetMsaaLevel and SetSideScales: the targets that change scale or host samples are
  // made again in one step.
  struct RetargetChanges {
    std::optional<Scale> output;
    std::optional<Scale> scene;
    std::optional<uint32_t> level;
    std::optional<SideScales> side;
  };
  bool Retarget(const RetargetChanges& changes, plume::RenderCommandList* list);
  // The side views' settings, once a frame at the boundary (BeginFrame): when what they ask for has
  // stood still for kSideSettle, the classes move (SetSideScales); one that cannot be made is asked
  // again after 3 s, 6 s ... up to 30 s while the previous scale goes on.
  void UpdateSideViews(plume::RenderCommandList* list);
  // A member of a side view class could not be made at its class's scale (video memory): the class
  // falls back one whole scale, the member is tried again at it, and the members that exist are made
  // at the new scale by the next UpdateSideViews. False when the class is at the guest's size
  // already.
  bool FallBackSideView(Target& target);
  // The game view is the main view's colour at the guest's 2 samples, the pause menu's and the
  // map's world view the same colour at the guest's 4: each logs once, and again when it changes,
  // the samples the host draws it with. Called for a target when it is made and when it is remade.
  void NoteMainViews(const Target& target);
  // The screen's size from the game (grcDevice's width and height): false
  // until the game has set it (read again on the next call).
  bool ScreenSize(uint32_t* width, uint32_t* height, bool quiet = false);
  // NoteDeclaredScale's slow path: a size not seen with this target before.
  void CheckDeclaredScale(Target& target, uint32_t size_bits);
  void AssignOwner(Target& target);
  // The tiles of `pixels` in `target`'s rows: columns [col0, col1), rows
  // [row0, row1); the tile is base + row * pitch_tiles + col, wrapped.
  static void TileSpan(const Target& target, const plume::RenderRect& pixels, uint32_t* col0,
                       uint32_t* col1, uint32_t* row0, uint32_t* row1);
  Inheritance Apply(Target& target, const plume::RenderRect& pixels, const Accesses& access);
  // Marks both aspects of `target`'s own tiles inside `pixels` (reach).
  void Taint(const Target& target, const plume::RenderRect& pixels);
  // Apply, the outputs' marks when it met inherited bytes, and Report.
  void Account(Target& target, const plume::RenderRect& pixels, const Accesses& access,
               const EdramEvent& event, Target* const* outputs, uint32_t output_count,
               int32_t tile);
  // Whether a kept access needs no walk at EndTiling (SettledClean for a
  // resolve or a test with outputs, Settled otherwise).
  bool SettledFor(const Pending& pending, const plume::RenderRect& pixels) const;
  // Logs what Apply found that is to be reported; `tile` < 0 outside tiling.
  // A take that took another identity's tiles is kept for its coverage check.
  void Report(const Target& target, const Accesses& access, const Inheritance& found,
              const EdramEvent& event, int32_t tile);
  void HarvestCoverage(uint32_t slot);
  // mcla_gpu_edram_capture: a capture of the next frame when the cvar's bits
  // hold `why` (kCapture*), 4 at most.
  void RequestCapture(uint32_t why);
  void Clear(Target& target, plume::RenderCommandList* list);
  void RetireFramebuffersOf(const Target* target);
  // Gives the shader views' slots back (deferred) and retires the views.
  void ReleaseViews(Target& target);

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  std::unordered_map<EdramKey, std::unique_ptr<Target>, KeyHash> targets_;
  std::unordered_map<FramebufferKey, std::unique_ptr<plume::RenderFramebuffer>,
                     FramebufferKeyHash>
      framebuffers_;
  std::vector<EdramKey> failed_;  // identities reported as impossible
  uint32_t grow_failures_logged_ = 0;
  uint32_t scale_move_failures_logged_ = 0;  // SetScales
  uint64_t frame_ = 0;
  uint64_t change_serial_ = 1;

  // Ownership: per aspect and EDRAM tile, the index of the
  // identity that wrote it last; the identities by index; the epoch, bumped
  // whenever an aspect of a tile changes hands; the (from << 16 | to) pairs
  // reported.
  std::array<std::array<uint16_t, kTileCount>, kAspectCount> tile_owner_{};
  std::vector<EdramKey> owner_keys_;
  uint32_t epoch_ = 1;
  std::vector<uint32_t> reported_pairs_;
  std::vector<uint32_t> listed_takes_;  // (from << 16 | to) of kTake over another identity
  bool owners_exhausted_logged_ = false;
  // Reach: per aspect and tile, 1 when the bytes there are, on
  // the console, partly another identity's (a write kept or blended them);
  // the inherited resolves not taken yet; the readers reported (kind << 62 |
  // id), the identities whose marked tiles a read was reported for.
  std::array<std::array<uint8_t, kTileCount>, kAspectCount> tile_taint_{};
  std::vector<uint32_t> inherited_resolves_;
  std::vector<uint64_t> reach_reported_;
  std::vector<uint16_t> tainted_reported_;
  std::array<bool, size_t(Reach::kCount)> reach_seen_{};
  std::function<void()> request_capture_;
  uint32_t capture_ = 0;  // mcla_gpu_edram_capture's bits
  uint32_t captures_ = 0;
  // Coverage checks: per frame slot, an occlusion query pool and what each
  // query checks; the capacity of the pools and what a frame wanted.
  bool aliasing_ = false;
  Scale resolution_scale_;
  // The scene's scale (SceneScale): the images of the screen's until DecideScene has run. It
  // reads the upscaler as the start found it, which can wait for the upscaler's probe, so it runs
  // on the first use of a scene identity, long after the game's own thread asked the same question.
  // SetScales changes it later. An upscaler that runs from the start also gives the host MSAA level
  // up to 1 here (msaa_level_), before any target that takes the level is made: HostSamplesFor and
  // Get call it first. MsaaLevel::BeginFrame keeps the level in step with the upscaler afterwards.
  void DecideScene();
  Scale scene_scale_;
  bool scene_decided_ = false;
  bool scene_phase_ = true;  // SetScenePhase
  // The scale was measured from the window against kAssumedScreenWidth/Height
  // (the screen's, or an FSR1 preset): ScreenSize checks that assumption.
  bool scale_from_window_ = false;
  uint32_t msaa_level_ = 2;
  // The samples of the game view and of the pause menu's and the map's world view last logged
  // (NoteMainViews); 0: none yet.
  uint32_t game_view_samples_ = 0;
  uint32_t pause_view_samples_ = 0;
  // The sample counts the device can do for every format an image of the screen is stored as
  // (bits 2, 4, 8), read at start (SupportedMsaaLevel); 1 always works.
  uint32_t msaa_supported_ = 0xFFu;
  // The side views (side_views.h): the scale each class is made at now; whether a member had to fall
  // back and the others still stand at the old scale (UpdateSideViews makes them again at once);
  // and the settings being staged: what they ask for, since when, and when a failed attempt is
  // asked again.
  using SideClock = std::chrono::steady_clock;
  static constexpr std::chrono::milliseconds kSideSettle{400};
  static constexpr std::chrono::seconds kSideRetry{3};
  static constexpr std::chrono::seconds kSideRetryMax{30};
  struct SideStage {
    bool staged = false;  // `wanted` is being waited for (the first of a value starts the wait)
    SideScales wanted;
    SideClock::time_point since{};
    SideClock::time_point retry_after{};
    std::chrono::seconds retry_delay = kSideRetry;
    bool failure_logged = false;
  };
  SideScales side_scales_;
  bool side_dirty_ = false;
  SideStage side_stage_;
  // The game's screen (ScreenSize), 0 until read.
  uint32_t screen_width_ = 0;
  uint32_t screen_height_ = 0;
  bool screen_unset_logged_ = false;
  // Identities whose uses classify at two scales (NoteDeclaredScale), each
  // reported once.
  std::vector<EdramKey> scale_conflicts_reported_;
  bool coverage_ = false;
  uint32_t slot_ = 0;
  std::vector<std::unique_ptr<plume::RenderQueryPool>> coverage_pools_;
  std::vector<std::vector<CoverageCheck>> coverage_checks_;
  uint32_t coverage_capacity_ = 0;
  uint32_t coverage_wanted_ = 0;
  std::vector<uint32_t> coverage_reported_;  // (from << 16 | to) of partial takes reported
  bool coverage_over_logged_ = false;
  // The tiled section open, and the accesses it keeps.
  bool tiling_ = false;
  std::vector<Pending> pending_;
  bool tiling_mismatch_logged_ = false;

  struct Stats {
    uint64_t created = 0;
    uint64_t grown = 0;
    uint64_t grown_bytes = 0;
    uint64_t framebuffers_created = 0;
    uint64_t barriers = 0;
    uint64_t cleared = 0;  // new textures initialized
    uint64_t walks = 0;          // NoteAccess calls that walked the tile map
    uint64_t tiles_taken = 0;    // aspect-tiles another identity wrote last, taken over (kTake)
    uint64_t depend_events = 0;  // accesses with a kDepend aspect that met another identity's
    uint64_t depend_tiles = 0;
    uint64_t read_events = 0;    // accesses whose kRead aspects did (and none kDepend did)
    uint64_t read_tiles = 0;
    uint64_t tiled_sections = 0;
    uint64_t tiled_kept = 0;     // accesses a tiled section kept (after merging repeats)
    uint64_t tiled_noted = 0;    // ... noted per tile at its end
    uint64_t checks = 0;          // coverage checks read
    uint64_t checks_full = 0;     // ... whose draw wrote every sample of its rectangle
    uint64_t checks_partial = 0;  // ... that did not
    uint64_t checks_partial_taken = 0;  // ... and had taken another identity's tiles (reported)
    uint64_t checks_over = 0;     // ... that counted more (overlapping triangles)
    uint64_t checks_unrecorded = 0;  // reserved, the draw not recorded
    uint64_t checks_wanting = 0;  // candidates with no check left (noted kDepend)
    uint64_t takes_unchecked = 0;  // draws that took another identity's tiles, unchecked
    uint64_t tainted = 0;          // aspect-tiles marked (a write kept another identity's bytes)
    uint64_t untainted = 0;        // ... taken again
    uint64_t tainted_reads = 0;    // marked aspect-tiles of its own an access read
    uint64_t inherited_resolves = 0;
    std::array<uint64_t, size_t(Reach::kCount)> reach{};
    uint64_t made_scaled = 0;       // targets made at the internal scale (images of the screen)
    uint64_t made_unscaled = 0;     // ... at the guest's size
    uint64_t declared_unknown = 0;  // classifications with no declared size (guest's size)
    uint64_t scale_conflicts = 0;   // uses whose declared size gives another scale than the target's
    uint64_t made_host_msaa = 0;    // targets made with other samples than the guest's
    uint64_t made_side = 0;         // targets made as a member of a side view class
    uint64_t trimmed = 0;           // textures released for want of video memory (Trim)
    uint64_t remade = 0;            // ... made again by a Get
    uint64_t rescaled = 0;          // targets made again at another scale or MSAA level (Retarget)
  };
  Stats stats_;
  uint32_t remake_failures_logged_ = 0;
};

}  // namespace mcla::gpu

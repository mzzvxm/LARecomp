#pragma once
// ===========================================================================
// MCLA GPU renderer -- the shared rear view (the host side)
// ===========================================================================
// The game's rear view mirror is one more render phase of the frame (phase 0x1000000, hooks/rear_view.cpp): the city and the racers drawn from behind into a 229x44 rectangle of the MAIN target. With
// mcla_gpu_mirror_view on, the host sends the draws of that phase, and its begin clear, into a small target of its own, scoped by two markers the guest puts in the command stream around the phase
// (mirror_view_link.h kMarkerBegin / kMarkerEnd, the one header both sides use; the guest calls NoteMirrorPhase, gpu.h; the host tells the guest what it does through mirror_view_link.h's Request, published in BeginFrame), and then stamps the finished picture into the rectangle at the end-of-scene copy of the main colour. The main
// target is untouched by the phase: no clear of the rectangle, no mirror depth in the scene depth, no host effect seeing a second camera's draws.
//
// THE IMAGES: one colour and one depth target in the main formats, both at
// a single sample. The guest's viewport is mapped into their own allocation.
// THE PHASE (mirror_view_rules.h PhaseTracker): BeginPhase from the begin marker, Use at the first draw or clear (barriers, the begin clear of the colour), the draws and the guest's clear land in the
// framebuffer through the Scene (scene.cpp RecordMirrorDraw, OnClear), EndPhase from the end marker: the colour to the readable layout, the resolve, the picture whole. A phase never outlives its frame.
// THE READER (this package): the HUD stamp, one quad into the rectangle of the main colour at the first copy of the main colour after the end marker (a held frame sends an empty phase: the stamp is
// drawn from the held picture). A redirected HUD rectangle without a usable picture gets the rear phase's black clear. The second reader, the side mirrors' glass overlay (mirror_overlay.h), takes
// the same picture (CurrentPicture, OverlayArmed). The two pipelines (the average of the
// samples, the stamp) are the host precache's (host_precache.h kMirrorView).
// LIFETIME: a redirected phase allocates the images. In play they are released after about 3 s without a request. A take keeps them until it ends. The production width is 768 pixels.
// The debug view can force a test size. The log accounts for held bytes.
//
//
//
//
// Threading: render thread only, after Initialize; Initialize and Shutdown on the lifecycle thread. NoteMirrorPhase is the guest's (gpu.h).
// ===========================================================================

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <plume_render_interface.h>

#include "edram.h"
#include "host_passes.h"
#include "mc_engine/cinematic/capture_visual.h"
#include "mirror_draws.h"
#include "mirror_view_rules.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class FrameRing;
class PassTiming;

class MirrorView {
 public:
  MirrorView();
  ~MirrorView();
  MirrorView(const MirrorView&) = delete;
  MirrorView& operator=(const MirrorView&) = delete;

  // The shaders are made when first needed (the switch is debug only): nothing here costs while it is off.
  void Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, EdramTargets& edram, PassTiming& pass_timing);
  // GPU idle and the FrameRing drained, before HostPasses shuts down.
  void Shutdown();

  // Publish this frame's readers and retire the inactive view.
  void BeginFrame();
  bool enabled() const { return mode_ != 0; }
  // The images or the shaders could not be made lately: no phase is redirected, and the request to the guest says so (mirror_view_rules.h RequestFor).
  bool Blocked() const { return frame_ < blocked_until_ || shaders_failed_; }

  // ---- the phase --------------------------------------------------------------------------------------------------------------------
  // The begin marker, with the rectangle the guest published (guest pixels of the main target) and the field the camera of THIS phase was built with (the marker's tag: mirror_view_link.h PhaseField,
  // the view's size, the stamp's crop and the overlay's lookup follow it). The marker's bucket also gives HUD eligibility. True when the phase's draws and clear are redirected.
  bool BeginPhase(const mirror_draws::Rect& rect, const mirror_view::PhaseField& field, bool hud_stamp);
  bool redirecting() const { return phase_.redirecting(); }
  bool suppressing() const { return phase_.suppressing(); }
  const mirror_draws::Rect& rect() const { return rect_; }
  // Where a prepared draw goes, and the count that says why a drop happened. The first draw that is a kView names the formats of the phase (Use).
  mirror_view::Route RouteDraw(const mirror_view::DrawFacts& facts);
  void NoteDrop() { ++stats_.dropped; }
  // The framebuffer the phase's draws and clears go into, ready to draw (the first call of a phase makes the images, moves them to their write layouts and clears the colour). The formats and the samples
  // are those of the first call; a null framebuffer means the images could not be made (the rest of the phase is dropped, and no new phase is asked for a while). `first` is true when the call
  // recorded commands outside a render pass: the Scene's bound framebuffer is gone.
  struct Target {
    plume::RenderFramebuffer* framebuffer = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    bool first = false;
  };
  Target Use(plume::RenderCommandList* list, plume::RenderFormat color, plume::RenderFormat depth, uint32_t samples);
  // The guest's begin clear of the phase, in the view's pixels (MapScissor of the clear's rectangle): `colour` four floats as the main target would store them (EncodeColorClear) or null.
  // After Use.
  void Clear(plume::RenderCommandList* list, const float* colour, bool depth, bool stencil, float z, uint32_t stencil_value, const plume::RenderRect& rect);
  // A viewport and a scissor of a draw (host pixels of the main target at `twentieths`/20 host pixels per guest pixel) as the view's.
  plume::RenderViewport MapViewport(const plume::RenderViewport& viewport, uint32_t twentieths) const;
  plume::RenderRect MapScissor(const plume::RenderRect& scissor, uint32_t twentieths) const;
  void NoteDraw() { ++stats_.draws; }
  // The end marker. True when it recorded commands outside a render pass (the view's resolve): the Scene's list state is gone.
  bool EndPhase(plume::RenderCommandList* list);

  // ---- the reader --------------------------------------------------------------------------------------------------------------------
  // The first copy of the main colour after a redirected phase stamps the HUD picture or its clear.
  bool StampArmed() const { return stamp_ != mirror_view::HudStamp::kNone; }
  // The stamp into `colour` (the main colour target, its host samples as the pipeline needs them) over `host` (the rectangle in the target's host pixels), cut to the HUD's own field when the view is wider
  // (mirror_view::HudCrop: the side mirrors made it so). True when drawn: the list state is gone.
  bool RecordStamp(plume::RenderCommandList* list, EdramTargets::Target& colour, const mirror_view::IRect& host);
  // Said by the Scene when the first copy came and a stamp was not possible: the frame's stamp is given up.
  void DisarmStamp() { stamp_ = mirror_view::HudStamp::kNone; }

  // ---- the stamp kept sharp ---------------------------------------------------------------------------------------------------------
  // The stamp is part of the scene colour, so the passes after it treat it as scenery: the game's motion blur smears it along the road's motion, and an upscaler accumulates it with the road's motion
  // vectors. Two passes undo that, both only in a frame that stamped.
  bool Stamped() const { return stamped_frame_ == frame_; }
  // After the game's motion blur draw, into its own target `layer` under `viewport`: the layer's alpha under the stamp is set to zero, so the tone map shows the sharp scene there. The list state is
  // gone when true.
  bool RecordBlurCut(plume::RenderCommandList* list, EdramTargets::Target& layer, const plume::RenderViewport& viewport);
  // The copy of the main colour that carries the stamp (the product the motion blur, the tone map and an upscaler read) and what the copy did to the colour.
  void NoteSceneCopy(const void* product, const mirror_view::CopyConversion& conversion) { copy_product_ = product; copy_ = conversion; }
  // After the upscaler, over its output (`twentieths`/20 output pixels per guest pixel): the stamp drawn again from the picture. Only when the upscaler read the stamped copy. The output is left
  // readable.
  bool RecordUpscaledStamp(plume::RenderCommandList* list, const void* product, HostImage& output, uint32_t twentieths);

  // The side mirrors' glass overlay (mirror_overlay.h) reads the same picture, including its completeness, bindless slot and age in milliseconds and renderer frames.
  // The end marker arms the overlay and the first copy of the main colour consumes it. An empty phase can reuse the last whole picture with the HUD visible or hidden.
  struct Picture {
    mirror_view::PictureAge age;
    bool whole = false;
    uint32_t slot = 0xFFFFFFFFu;  // kInvalidBindlessSlot
    uint32_t width = 0;
    uint32_t height = 0;
  };
  Picture CurrentPicture() const;
  bool CaptureOverlayWanted() const;
  void CaptureOverlay(plume::RenderCommandList* list, plume::RenderQueryPool* coverage);
  bool CaptureNeedsCoverage() const { return capture_overlay_ && !capture_stamp_; }
  plume::RenderQueryPool* CaptureCoverage() const { return capture_coverage_; }
  const HostImage* CaptureImage() const { return capture_valid_ ? &capture_ : nullptr; }
  uint64_t CaptureAgeFrames() const { return capture_age_frames_; }
  mc::cinematic::capture::visual::FrameStamp CaptureOrigin() const { return capture_origin_; }
  mc::cinematic::capture::visual::Absence CaptureAbsence() const {
    return mc::cinematic::capture::visual::TermAbsence(enabled(), capture_stamp_ || capture_overlay_);
  }
  // The field (degrees across and up) of the picture the readers hold: the tag of the phase that drew it. False = no tag (no camera had been built when it began). The glass overlay's lookup needs exactly this.
  bool PictureField(float* hfov_deg, float* vfov_deg) const;
  bool OverlayArmed() const { return overlay_armed_; }
  void DisarmOverlay() { overlay_armed_ = false; }

  // The video memory the images hold.
  uint64_t HeldBytes() const;

  struct Stats {
    uint64_t phases = 0;             // redirected phases begun
    uint64_t completed = 0;          // ... whose end came
    uint64_t draws = 0;              // draws recorded into the view
    uint64_t dropped = 0;            // draws of a redirected phase left out (they cannot go into the view)
    uint64_t clears = 0;             // the guest's clears redirected into the view
    uint64_t phases_without_clear = 0;
    uint64_t stamps = 0;
    uint64_t stamp_failed = 0;
    uint64_t blur_cuts = 0;
    uint64_t upscaled_stamps = 0;
    uint64_t images_made = 0;
    uint64_t image_failures = 0;
  };
  const Stats& stats() const { return stats_; }

 private:
  bool MakeShaders();
  bool EnsureImages(plume::RenderFormat color, plume::RenderFormat depth, uint32_t samples);
  void ReleaseImages();
  // The pipelines are the host precache's (host_precache.h kMirrorView): listed at the start where the switch is on, made in the background otherwise (AddLive); null while one is being made (the readers
  // try again in the next frame: the render thread never waits for a compile) or when it failed.
  plume::RenderPipeline* ResolvePipeline(plume::RenderFormat format, bool* pending);
  plume::RenderPipeline* StampPipeline(plume::RenderFormat format, uint32_t host_samples, bool* pending);
  plume::RenderPipeline* SharpPipeline(plume::RenderFormat format, uint32_t host_samples, bool* pending);
  plume::RenderPipeline* Pipeline(uint32_t variant, bool* pending);
  std::unique_ptr<plume::RenderPipeline> MakeVariant(uint32_t variant);
  static uint32_t ResolveVariant(plume::RenderFormat format);
  static uint32_t StampVariant(plume::RenderFormat format, uint32_t host_samples);
  static uint32_t SharpVariant(plume::RenderFormat format, uint32_t host_samples);
  void ListBase();
  void ListLive(plume::RenderFormat color, uint32_t samples);
  uint32_t PictureSlot() const;
  mirror_view::Class SizeClass() const;
  void Census(bool force);

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  HostPasses* passes_ = nullptr;
  EdramTargets* edram_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  std::unique_ptr<plume::RenderShader> resolve_shader_;
  std::unique_ptr<plume::RenderShader> stamp_shader_;
  std::unique_ptr<plume::RenderShader> sharp_shader_;
  bool shaders_failed_ = false;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> pipelines_;  // by variant (ResolveVariant, StampVariant): the colour format and, for the stamp, the host samples
  std::unordered_set<uint32_t> listed_;                                           // with the host precache (at the start, or in the background)
  std::unordered_set<uint32_t> failed_;
  bool base_listed_ = false;

  // The setting as BeginFrame read it: 0 off, 1 the card's class, 2 to 4 the Low, Mid or High size.
  int32_t mode_ = 0;
  uint64_t frame_ = 0;
  uint64_t blocked_until_ = 0;  // the frame before which the images are not asked for again after a failure

  // The phase.
  mirror_view::PhaseTracker phase_;
  bool phase_hud_stamp_ = false;
  mirror_view::ViewFormats formats_;
  mirror_view::Plan plan_;
  mirror_view::Plan picture_plan_;   // the plan of the picture the readers hold (plan_ of the phase that finished it): its field decides the stamp's crop
  mirror_view::PhaseField phase_field_;    // the field the open phase's camera was built with (its begin marker's tag)
  mirror_view::PhaseField picture_field_;  // the same for the picture the readers hold (phase_field_ of the phase that finished it)
  mirror_view::PhaseField logged_field_;   // the last tag the log line named
  mirror_draws::Rect rect_;
  bool used_ = false;            // Use has made the images ready in this phase
  bool failed_phase_ = false;    // the images could not be made: the rest of the phase is dropped
  uint32_t clears_in_phase_ = 0;
  bool no_clear_logged_ = false;

  // The images.
  HostImage colour_;
  HostImage resolved_;  // one sample, only above one sample of the colour
  std::unique_ptr<plume::RenderTexture> depth_;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer_;
  plume::RenderFormat depth_format_ = plume::RenderFormat::UNKNOWN;
  plume::RenderTextureLayout depth_layout_ = plume::RenderTextureLayout::UNKNOWN;
  uint32_t samples_ = 1;
  bool colour_new_ = false;      // made since the last clear: the depth is cleared too (the first use of a new image)
  bool whole_ = false;           // a finished picture exists
  uint64_t picture_ms_ = 0;   // when the picture was finished
  uint64_t picture_frame_ = 0, capture_age_frames_ = 0;
  mc::cinematic::capture::visual::FrameStamp picture_origin_{}, capture_origin_{};
  bool CaptureRequested() const;
  void CaptureBeforeRead(plume::RenderCommandList* list);
  bool capture_valid_ = false, capture_stamp_ = false, capture_overlay_ = false;
  plume::RenderQueryPool* capture_coverage_ = nullptr;
  HostImage capture_;
  mirror_view::HudStamp stamp_ = mirror_view::HudStamp::kNone;
  // This frame's stamp, for the two passes that keep it sharp.
  uint64_t stamped_frame_ = ~uint64_t(0);
  mirror_draws::Rect stamped_rect_;
  bool stamped_picture_ = false;  // the picture, not the black clear
  uint32_t stamped_slot_ = 0;
  mirror_view::Crop stamped_crop_;
  const void* copy_product_ = nullptr;
  mirror_view::CopyConversion copy_;
  HostImage upscaled_stamp_;
  bool capture_take_ = false;    // sampled at the start of this renderer frame
  bool overlay_armed_ = false;   // the end marker of this frame came with a whole picture and the overlay's copy has not
  mirror_view::Lifetime life_;

  Stats stats_;
  uint64_t census_frame_ = 0;
  uint64_t census_phases_ = 0;
  bool image_failure_logged_ = false;
  bool shaders_failure_logged_ = false;
};

}  // namespace mcla::gpu

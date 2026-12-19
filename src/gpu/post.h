#pragma once
// ===========================================================================
// MCLA GPU renderer -- anti-aliasing of the composed scene, before the UI
// ===========================================================================
// FXAA and SMAA run at the composite record (Scene::OnComposite).
// The end of the game's post chain
// (sub_8260EFD0) left the scene's image in its EDRAM target -- the UI target,
// colour k_8_8_8_8@720 pitch 1280 1x in every scene measured -- nothing has
// copied it yet, and what the frame draws next is the UI (or, in the pause,
// the photo mode and the garage, a copy of this image under a UI drawn in
// another target). Smoothing it there leaves the UI's text and lines alone.
// It also changes what the guest resolves into the front buffer: photos and
// the album see the anti-aliased image, as on a console that did this.
//
// mcla_gpu_aa (live): off | fxaa | smaa.
//   fxaa  the target -> a copy with the luma in alpha (post_luma_ps); FXAA 3.11
//         (Xenia's "fxaa" preset) from the copy into the target.
//   smaa  the target -> a copy; SMAA 1x: edges (cleared first), blending
//         weights (with AreaTex and SearchTex), neighbourhood blending from the
//         copy into the target.
// Both write the target's RGB only: its alpha stays the guest's. The region is
// the guest rectangle the scene's draws covered (Scene's extent of the target)
// at the target's resolution scale. The images are made at that size,
// R8G8B8A8_UNORM (and R8G8_UNORM for the edges), and retired when it changes;
// the SMAA lookup textures are uploaded once, on first use.
//
// A target that is not single-sampled R8G8B8A8_UNORM is left alone: counted,
// logged once per identity.
//
// Pipelines: only the mode that is on at Initialize has its pipelines made there (the copy for both;
// FXAA's pass; SMAA's three). With the default (off) none are, and the first frame a mode is asked
// for starts making what it lacks on a worker thread (background_build.h); the frames until it is
// done are not smoothed. A mode switched to later finds its missing ones the same way.
//
// The passes leave the target in COLOR_WRITE and no framebuffer bound; the
// caller forgets its bindings (they set their own layout, pipeline, viewport
// and scissor).
//
// Threading: render thread only, after Initialize.
// ===========================================================================

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>

#include <plume_render_interface.h>

#include "background_build.h"
#include "edram.h"
#include "host_passes.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class PassTiming;
class UploadRing;

class PostAa {
  friend struct HostOutputImageFailureTest;
 public:
  enum class Mode : uint8_t { kOff, kFxaa, kSmaa };

  PostAa() = default;
  ~PostAa();
  PostAa(const PostAa&) = delete;
  PostAa& operator=(const PostAa&) = delete;

  bool Initialize(Device& device, BindlessHeap& heap, UploadRing& upload, HostPasses& passes,
                  EdramTargets& edram, PassTiming& pass_timing);
  // GPU idle, before HostPasses and the BindlessHeap shut down.
  void Shutdown();
  bool HasBuildWorker() const { return build_.Busy(); }

  // mcla_gpu_aa, read once a frame at the composite record, off included: a
  // change is logged and the summary names the mode of the last frame read. A change also makes
  // the pipelines that failed to be made in the background be tried again. A mode whose pipelines
  // failed is returned as kOff until the setting changes.
  Mode FrameMode();
  // mcla_gpu_aa as it is now, without FrameMode's note (the HDR scene asks at its tone map), with
  // the same rule for a mode that cannot run (kOff, so it does not hold the HDR scene off).
  Mode CurrentMode() const;

  // The composed scene in `target`, `width` x `height` guest pixels from its
  // origin: `mode`'s passes into `list` (outside a render pass; `slot` the
  // frame's upload slot). True only after the final draw is recorded. False
  // leaves the scene target's layout and the caller's graphics bindings alone.
  bool Apply(plume::RenderCommandList* list, uint32_t slot, Mode mode,
             EdramTargets::Target& target, uint32_t width, uint32_t height);

  std::string TakeSummary();

 private:
  struct LumaPush {  // hlsl/post_luma_ps.hlsl
    uint32_t source;
  };
  struct FxaaPush {  // hlsl/fxaa_ps.hlsl
    uint32_t source;
    uint32_t reserved;
    float rcp_x;
    float rcp_y;
  };
  struct SmaaPush {  // hlsl/smaa_ps.hlsl
    uint32_t source;
    uint32_t second;
    uint32_t area;
    uint32_t search;
    float metrics[4];  // 1 / width, 1 / height, width, height
  };
  static_assert(sizeof(SmaaPush) <= HostPasses::kPushConstantBytes);

  // The final pass into `target`, RGB only, using the framebuffer admitted by Apply.
  void DrawIntoTarget(plume::RenderCommandList& list, EdramTargets::Target& target,
                      plume::RenderFramebuffer& framebuffer, uint32_t width, uint32_t height,
                      const plume::RenderPipeline& pipeline, const void* push, uint32_t push_size,
                      std::string_view label);
  // AreaTex and SearchTex into their textures, once. False when the upload
  // memory or the textures are missing.
  bool UploadLookups(plume::RenderCommandList* list, uint32_t slot);

  // The pipelines, one bit each (the pieces a mode needs, ModePieces).
  enum Piece : uint32_t { kLuma = 1, kFxaa = 2, kEdges = 4, kWeights = 8, kBlend = 16 };
  struct Pipelines {
    std::unique_ptr<plume::RenderPipeline> luma;
    std::unique_ptr<plume::RenderPipeline> fxaa;
    std::unique_ptr<plume::RenderPipeline> edges;
    std::unique_ptr<plume::RenderPipeline> weights;
    std::unique_ptr<plume::RenderPipeline> blend;
  };
  static uint32_t ModePieces(Mode mode);
  // The pieces `mode` needs that are not made yet.
  uint32_t Missing(Mode mode) const;
  // No piece `mode` lacks failed to be made: the mode can run, now or when the build ends.
  bool Runnable(Mode mode) const;
  // Makes `pieces` into `into`; the pieces that failed (Device logged why). Lifecycle thread at
  // Initialize, or the build's worker thread: reads only the shaders and `passes_`.
  uint32_t MakePieces(uint32_t pieces, Pipelines* into);
  // Takes the pieces `made` holds into the members.
  void Adopt(Pipelines& made);
  // Render thread, from Apply: `mode`'s pipelines are all made. When some are missing, starts
  // (or waits for) the background build and says no.
  bool PipelinesReady(Mode mode);
  bool EnsureAaImages(Mode mode, uint32_t width, uint32_t height);

  Device* device_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  UploadRing* upload_ = nullptr;
  HostPasses* passes_ = nullptr;
  EdramTargets* edram_ = nullptr;
  PassTiming* pass_timing_ = nullptr;

  std::unique_ptr<plume::RenderShader> luma_shader_;
  std::unique_ptr<plume::RenderShader> fxaa_shader_;
  std::unique_ptr<plume::RenderShader> smaa_edges_shader_;
  std::unique_ptr<plume::RenderShader> smaa_weights_shader_;
  std::unique_ptr<plume::RenderShader> smaa_blend_shader_;
  std::unique_ptr<plume::RenderPipeline> luma_pipeline_;
  std::unique_ptr<plume::RenderPipeline> fxaa_pipeline_;
  std::unique_ptr<plume::RenderPipeline> smaa_edges_pipeline_;
  std::unique_ptr<plume::RenderPipeline> smaa_weights_pipeline_;
  std::unique_ptr<plume::RenderPipeline> smaa_blend_pipeline_;
  // The background build: what the worker made (written by it, taken by Adopt after Collect), the
  // pieces it was asked for and the ones that failed, and how long it took.
  BackgroundBuild build_;
  Pipelines build_made_;
  uint32_t build_pieces_ = 0;
  uint32_t build_failed_pieces_ = 0;
  uint64_t build_ns_ = 0;
  uint32_t failed_pieces_ = 0;  // not tried again until mcla_gpu_aa changes (FrameMode)

  HostImage copy_;     // the scene, and for FXAA its luma in alpha
  HostImage edges_;    // SMAA
  HostImage weights_;  // SMAA

  // SMAA's lookup textures (thirdparty/smaa/Textures).
  std::unique_ptr<plume::RenderTexture> area_;
  std::unique_ptr<plume::RenderTextureView> area_view_;
  std::unique_ptr<plume::RenderTexture> search_;
  std::unique_ptr<plume::RenderTextureView> search_view_;
  uint32_t area_slot_ = 0xFFFFFFFFu;
  uint32_t search_slot_ = 0xFFFFFFFFu;
  bool lookups_ready_ = false;

  std::unordered_set<uint64_t> reported_targets_;
  Mode reported_mode_ = Mode::kOff;

  struct Stats {
    uint64_t fxaa = 0;
    uint64_t smaa = 0;
    uint64_t skipped_target = 0;  // not single-sampled R8G8B8A8_UNORM
    uint64_t failed = 0;          // destination, framebuffer, image, slot or lookup unavailable
    uint64_t pending = 0;         // asked for before the background build made the pipelines
  };
  Stats stats_;
};

}  // namespace mcla::gpu

#pragma once
// ===========================================================================
// MCLA GPU renderer -- the guest's front buffer on the window
// ===========================================================================
// D3DDevice_Swap
// (sub_82419E98) hands the display the front buffer EndFrame resolved RT0
// into, through a fetch constant it builds from the texture's header: format
// 50 -> 6 and 7 -> 54, the signs, num_format and swizzle from the device's
// swap control dword (dev+13608; 0x28280106 in MCLA: swizzle (Z, Y, X, 1),
// unsigned). The front buffer is read through that fetch like any texture
// (textures.h): the resolve product of the UI composite, or guest memory when
// there is none -- what the display would scan out (logged once).
//
// The display's gamma table (dev+15004: 256 entries per channel, 10 bits,
// built by D3DDevice_SetGammaRamp from the identity through the BT.709
// display table at 0x828CDA48) lives in a 256x1 float texture, written again
// whenever the bytes change; an all-zero table (the device not built yet)
// presents through the identity instead, logged once.
//
// Fit: the image keeps its aspect, centred, black around it (letterbox) -- or, for a frame the
// renderer was told to show at a wider aspect (SetDisplayAspect: an ultrawide window, mc_engine/
// ultrawide.h), the picture the game drew squeezed sideways is stretched to that aspect, which is
// the window's, and fills it. With the ASPECT RATIO setting the picture lies in the FRAME instead
// (SetFrameAspect, mc_engine/display/frame_fit.h): the largest rectangle of the chosen shape in the window,
// centred, pure black around it; the stretched picture is the frame, any other (a movie, a loading
// screen) keeps its own shape in the middle of the frame. Sampled with the table applied per texel before the bilinear mix
// (hlsl/present_ps.hlsl). An idle present (the guest not swapping) shows the
// last front buffer again. The SDK presenter's present_effect does not apply in
// this mode (logged at startup); the renderer's own FSR1 does:
//
// FSR1 (mcla_gpu_fsr, live): when the letterbox is larger
// than the front buffer on both axes, the SDK presenter's chain -- the table
// applied into an intermediate at the front buffer's size (the present pass
// itself, 1:1), EASU passes of at most 2x per axis up to the letterbox (at most
// mcla_gpu_fsr_max_passes), RCAS 1:1 into the back buffer with the sharpness
// 2^-mcla_gpu_fsr_sharpness. When the passes stop short of the letterbox, RCAS
// goes into an intermediate and the present's bilinear stretch (without the
// table) finishes. Otherwise -- no upscale on an axis -- the bilinear present.
// The intermediates are R16G16B16A16_FLOAT (the table's 10 bits survive), made at the sizes
// asked for and retired when they change.
//
// HDR10 (hdr.h): with an HDR10 back buffer the passes that write it -- the present, the stretch and
// RCAS's last pass -- are the variants whose last step is hlsl/hdr_output.hlsli (the SDR code
// values decoded, placed at paper white, rolled off, PQ encoded). The table, EASU and the
// intermediates stay SDR code values, so the picture is mixed and sharpened as it is in SDR and
// DISPLAY GAMMA means the same. A guest frame that kept its UI as a layer (frame_layers.h) is read
// from the two layers composed (hdr_scene.h) instead of the front buffer: its code values may exceed
// 1, so the table is read as before up to 1 and goes on above 1 by the slope of its last step
// (kHdrFlagExtendedCodes). The pass that first reads the frame at 1:1 -- the present at 1:1, FSR1's
// table pass, the scaled present's table pass -- takes the sum of the layers itself (the UI over the
// scene, hlsl/hdr_compose.hlsli; kHdrFlagComposeLayers, mcla_gpu_hdr_compose_in_present), so no float
// image of it is made; a bilinear present that scales reads four texels a pixel and uses the float
// image HdrScene::Compose draws (RGBA16F), as does the debug view (mcla_gpu_hdr_layers_view).
//
// FSR1's pipelines (the table's intermediate pass, EASU, RCAS into an intermediate and RCAS into
// the back buffer: four of them) are made at Initialize only when mcla_gpu_fsr is on then. With the
// default (off) the first frame that would use FSR1 (the letterbox larger than the picture on both
// axes) starts making them on a worker thread (background_build.h) and the frames until it is done take
// the bilinear route; a later HDR/SDR switch makes the new set's RCAS with the rest of its passes
// once FSR1 has been wanted. The bilinear stretch and the scaled present's table pass are not
// FSR1's alone (the scaled present of a window at least three times the picture's area uses them
// too): they are made at Initialize always.
//
// Dither (mcla_gpu_present_dither): the last pass that writes the back buffer -- the present, the
// stretch or RCAS, whichever the route ends with -- adds a threshold of -0.5 .. +0.5 of one code of
// the back buffer (8-bit SDR, 10-bit HDR10) to the colour in its encoding, after the gamma table or
// the PQ encode, just before the hardware rounds it (hlsl/output_dither.hlsli): a slow gradient
// such as the sky at dusk shows less banding where the picture has more precision than the target.
// The pattern is the same on every frame. The passes that write an intermediate, the flicker
// probe's DrawUnscaled and a test's own pushes leave it out (the push's dither_lsb is 0), and so
// does the HDR test pattern. Frame generation paints its present images through the same Draw, so
// the real and the generated frames carry it; the pacer's copy is texel for texel. DLSS frame
// generation's own interpolated frames come out of NVIDIA's pass, which is given the dithered back
// buffer and picture without UI, and cannot be dithered after it.
//
// Threading: render thread only, after Initialize.
// ===========================================================================

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include <plume_render_interface.h>

#include "background_build.h"
#include "guest_device.h"
#include "hdr.h"
#include "host_passes.h"
#include "records.h"
#include "textures.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class FrameRing;
class HdrScene;
class PassTiming;
class TextureCache;
class UploadRing;

class PresentPass {
  friend struct HostOutputImageFailureTest;
 public:
  static constexpr uint32_t kMaxFsrPasses = 4;  // EASU passes, as the SDK's maximum

  PresentPass() = default;
  ~PresentPass();
  PresentPass(const PresentPass&) = delete;
  PresentPass& operator=(const PresentPass&) = delete;

  // `hdr`: the back buffer is HDR10 (SwapChain::hdr()), `target_format` its format.
  bool Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, UploadRing& upload,
                  HostPasses& passes, TextureCache& textures, PassTiming& pass_timing,
                  plume::RenderFormat target_format, bool hdr);
  // GPU idle, before HostPasses and the BindlessHeap shut down.
  void Shutdown();
  bool HasBuildWorker() const { return fsr_build_.Busy(); }

  // The passes that write the back buffer come in two sets, for an SDR and for an HDR10 back buffer
  // (mcla_gpu_hdr is live: Renderer::SwitchHdr). Initialize made the one it was given and uses it.
  // BuildOutput makes the other, once and without using it; false (logged) when a shader or a
  // pipeline could not be made, with nothing changed. UseOutput then points the passes at it, for
  // the back buffer the swap chain has made in `target_format` from now on; it needs no idle GPU
  // (nothing is destroyed), only a frame boundary. Both are render thread.
  bool BuildOutput(plume::RenderFormat target_format, bool hdr);
  void UseOutput(bool hdr);
  bool has_output(bool hdr) const { return outputs_[hdr ? 1 : 0].built; }
  // The set the passes use now.
  bool hdr_output() const { return hdr_; }

  // A guest present: the front buffer and the table it shows from now on.
  void OnGuestPresent(const PresentRecord& record);
  TextureFetch GuestFront() const { return have_front_ ? ReadTextureFetch(front_dwords_) : TextureFetch{}; }

  // HDR10 only: the levels Draw puts in its constants, each frame before it.
  void SetHdrLevels(const HdrLevels& levels) { hdr_levels_ = levels; }
  // Encode a finished BGRA8 SDR frame into a bound HDR10 target, at the same extent.
  bool BuildSdrTransport(PresentOutput output, plume::RenderFormat target_format);
  void DrawSdrTransport(plume::RenderCommandList& list, const HostImage& sdr,
                        PresentOutput output, float white) const;
  // The game's display gamma table as the last guest present left it, the green channel as the
  // table value over 1023 per code (HDR stage 3 inverts the viewing transfer through it, hdr_tonemap.h).
  // False while the table was not built yet (all zero): the identity applies.
  bool GreenGammaTable(float out[256]) const;
  // HDR10 only: where Prepare takes the frame from when the guest frame kept its UI as a layer
  // (hdr_scene.h) -- the float image of the scene and the UI composed -- instead of the front
  // buffer. Not owned; null: the front buffer always.
  void SetHdrScene(HdrScene* scene) { hdr_scene_ = scene; }

  // The aspect ratio the next frames are shown at: the front buffer is stretched sideways to it
  // before it is fitted into the window (mc_engine/display/ultrawide.h: the game drew the scene with a
  // camera of this aspect into its 16:9 image). 0, or the front buffer's own aspect: shown as it
  // is. Once per frame, before Prepare; it holds for PrepareImage and Draw after it.
  void SetDisplayAspect(double aspect) { display_aspect_ = aspect; }
  // The aspect ratio of the frame the picture lies in (mc_engine/display/frame_fit.h): 0, or the game's own
  // 16:9, is no frame (the window itself, as it always was). Every picture is placed in it, the stretched
  // one filling it; the bars are what the back buffer's clear leaves. Once per frame, with SetDisplayAspect.
  void SetFrameAspect(double aspect) { frame_aspect_ = aspect; }

  // Outside any render pass: binds the front buffer (its upload, if it comes
  // from memory) and writes the table when it changed, into `list`; with FSR1
  // on and an upscale to a letterbox in `width` x `height`, records the passes
  // before the back buffer's (the table, EASU, and RCAS when a stretch follows).
  void Prepare(plume::RenderCommandList* list, uint32_t slot, uint32_t width, uint32_t height);
  // Inside the back buffer's render pass, cleared by the caller: draws the
  // front buffer fitted into `width` x `height` -- the size Prepare had. Nothing
  // before the first guest present.
  void Draw(plume::RenderCommandList* list, uint32_t width, uint32_t height);
  // The same pass 1:1 into a target of source_width() x source_height()
  // (the flicker probe); not counted in the summary, and without the dither.
  void DrawUnscaled(plume::RenderCommandList* list);

  // The same as Prepare for a picture the caller made: `image` (an image of code values that may
  // exceed 1, as HdrScene's: RGBA16F, the display table read by the extended-code rule;
  // `interpolated`: between the table's entries, as for the float scene) fitted into `width` x
  // `height` where the front buffer would be. Frame generation's generated frame is shown this way
  // (frame_generation.h). Needs the table written (a Prepare ran before). Outside a render pass; Draw
  // then draws it. The route's log lines stay quiet: they describe the real frame.
  // `gap`: the first columns and rows of `image` that hold no picture (FrameLayers::Frame::gap, an
  // image of the frame layers); the table pass reads the texels at or before it at `gap`, as the
  // guest's resolve does for the front buffer. 0 for an image that is whole (a generated frame).
  void PrepareImage(plume::RenderCommandList* list, uint32_t width, uint32_t height,
                    const HostImage& image, bool interpolated, uint32_t gap = 0);

  // The letterbox of the last Prepare or PrepareImage: where the picture lies in the `width` x `height`
  // target it was prepared for, in pixels. The display's table texture (a bindless slot, the 256x1 float
  // image) and the HDR10 output's levels: what a pass that puts another image into the window as the
  // picture is put there needs (DLSS frame generation's UI buffer, dlssg_ui_ps.hlsl).
  void LastFit(uint32_t* x, uint32_t* y, uint32_t* width, uint32_t* height) const {
    *x = fit_.x;
    *y = fit_.y;
    *width = fit_.w;
    *height = fit_.h;
  }
  uint32_t ramp_slot() const { return ramp_slot_; }
  bool ramp_ready() const { return ramp_written_; }
  const HdrLevels& hdr_levels() const { return hdr_levels_; }

  // What Prepare bound for this frame.
  bool source_ready() const { return source_ready_; }
  uint32_t source_width() const { return source_width_; }
  uint32_t source_height() const { return source_height_; }
  // The front buffer's texture key and the size of what the pass reads of it, after a Prepare that
  // bound it (source_ready); false before one (or for PrepareImage's picture).
  bool front_key(TextureKey* key) const {
    if (key) {
      *key = front_key_;
    }
    return front_key_valid_;
  }

  std::string TakeSummary();

 private:
  // The letterbox: the largest rectangle of the source's aspect (`aspect` when it is not 0: the
  // source stretched sideways to it), centred, on whole pixels, in a `width` x `height` target.
  struct Fit {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t w = 0;
    uint32_t h = 0;
  };
  // `frame_aspect`: SetFrameAspect's (mc_engine/display/frame_fit.h PlaceSource does the arithmetic).
  static Fit FitOf(uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height,
                   double aspect = 0.0, double frame_aspect = 0.0);
  // The tail of Prepare and PrepareImage: the letterbox, FSR1's passes or the table pass, for the
  // source bound.
  void PrepareRoute(plume::RenderCommandList* list, uint32_t width, uint32_t height);
  // Draw's body: false when there is nothing to draw. `aspect`: FitOf's. `dither_lsb`: Push::dither_lsb.
  bool RecordDraw(plume::RenderCommandList* list, uint32_t width, uint32_t height, double aspect,
                  double frame_aspect, float dither_lsb);
  // The bilinear present of `source` (`width` x `height` texels) into `fit`,
  // with `pipeline` (the table applied, or not); inside a render pass.
  // `gap`: Push::gap, for a source that is an image of the frame layers. `dither_lsb`:
  // Push::dither_lsb.
  void RecordFitted(plume::RenderCommandList* list, plume::RenderPipeline* pipeline,
                    uint32_t source, uint32_t source_width, uint32_t source_height,
                    const Fit& fit, uint32_t gap, float dither_lsb);
  // One code of the back buffer the passes in use write, in the encoding they write it in, for
  // the dither (hlsl/output_dither.hlsli); 0 when mcla_gpu_present_dither is off or the target is
  // not an 8- or 10-bit UNORM one.
  float DitherLsb() const;

  struct Push {
    uint32_t source;
    uint32_t ramp;
    uint32_t source_width;
    uint32_t source_height;
    float origin_x;
    float origin_y;
    float scale_x;
    float scale_y;
    // The HDR10 variants only (hlsl/hdr_output.hlsli HdrLevels); the others read the 32 bytes above
    // (and `gap` below).
    float hdr_white;
    float hdr_peak;
    float hdr_knee;
    uint32_t hdr_flags;
    // The source texels before this column and row are read at it (PrepareImage's gap); 0 for the
    // front buffer, a resolve product, and for an image the table was already applied to.
    uint32_t gap;
    // One code of the back buffer in its encoding (1/255; HDR10 1/1023): the last pass's dither
    // (hlsl/output_dither.hlsli). 0 for every pass that writes an intermediate.
    float dither_lsb;
    // kHdrFlagComposeLayers only: the UI layer's slot (`source` is then the scene). 0 otherwise.
    uint32_t ui;
    // kHdrFlagComposeLayers only: the HUD fade (ui_fade.h), the UI layer's share of the frame, 0..1,
    // the factor the compose pass gets as its ui_alpha. 1 otherwise (no fade).
    float ui_alpha;
  };
  static_assert(sizeof(Push) == 64 && sizeof(Push) <= HostPasses::kPushConstantBytes);

  // FSR1.
  struct EasuPush {  // hlsl/fsr_easu_ps.hlsl
    uint32_t source;
    uint32_t reserved;
    float ratio_x;  // input size / output size
    float ratio_y;
    float input_size_inv_x;
    float input_size_inv_y;
  };
  struct RcasPush {  // hlsl/fsr_rcas_ps.hlsl
    uint32_t source;
    float sharpness;  // 2^-stops
    int32_t output_x;
    int32_t output_y;
    int32_t input_max_x;
    int32_t input_max_y;
    // The HDR10 variant only (hlsl/hdr_output.hlsli HdrLevels).
    // CHECK: these land at byte 24, 28, 32 and 36, as in the HLSL cbuffer (and with -fvk-use-dx-layout
    // on Vulkan); the SDK's dxc here has no SPIR-V back end, so only the DXIL builds were compiled.
    float hdr_white;
    float hdr_peak;
    float hdr_knee;
    uint32_t hdr_flags;
    // As Push::dither_lsb; 0 for RCAS into an intermediate.
    // CHECK: lands at byte 40 of the HLSL cbuffer (the next 4-byte slot after hdr_flags).
    float dither_lsb;
  };
  static_assert(sizeof(EasuPush) <= HostPasses::kPushConstantBytes &&
                sizeof(RcasPush) <= HostPasses::kPushConstantBytes);
  // chain_[0] the table's output at the source size, [1..n] the EASU passes',
  // [n + 1] RCAS's when the stretch follows.
  // kRamped: the table applied 1:1 into ramped_ first, then the bilinear
  // stretch without the table (PrepareRamped).
  enum class Route : uint8_t { kBilinear, kFsr, kFsrStretch, kRamped };
  // `index` at `width` x `height` (HostPasses::EnsureImage); counted when it
  // cannot be made.
  bool EnsureIntermediate(uint32_t index, uint32_t width, uint32_t height);
  // Prepare's FSR1 half: the passes before the back buffer's, and route_.
  void PrepareFsr(plume::RenderCommandList* list, const Fit& fit);
  // FSR1's pipelines (ramp_pipeline_, easu_pipeline_, rcas_offscreen_pipeline_ and the set in use's
  // RCAS) are all made. When some are missing, starts the background build (or waits for the one
  // running) and says no: the frame takes the bilinear route. Render thread.
  bool FsrPipelinesReady();
  // What the background build made, into the members (and the RCAS of the set it was made for).
  void AdoptFsrPipelines();
  // Prepare's bilinear half when the present scales: the table once per
  // source texel into ramped_ (kRamped), instead of once per texel each
  // back buffer pixel reads (four).
  void PrepareRamped(plume::RenderCommandList* list);

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  UploadRing* upload_ = nullptr;
  HostPasses* passes_ = nullptr;
  TextureCache* textures_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  std::unique_ptr<plume::RenderShader> shader_;
  // FSR1.
  std::unique_ptr<plume::RenderShader> easu_shader_;
  std::unique_ptr<plume::RenderShader> rcas_shader_;
  std::unique_ptr<plume::RenderShader> stretch_shader_;
  std::unique_ptr<plume::RenderPipeline> sdr_rgb10_pipeline_;
  std::unique_ptr<plume::RenderPipeline> ramp_pipeline_;          // present_ps into an intermediate
  std::unique_ptr<plume::RenderPipeline> easu_pipeline_;
  std::unique_ptr<plume::RenderPipeline> rcas_offscreen_pipeline_;  // into an intermediate
  // The passes that write the back buffer, for an SDR ([0]) and an HDR10 ([1]) one. The HDR10 set
  // has shaders of its own (shader_, rcas_shader_ and stretch_shader_ stay for the intermediates).
  struct Output {
    bool built = false;
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
    std::unique_ptr<plume::RenderShader> hdr_shader;
    std::unique_ptr<plume::RenderShader> rcas_hdr_shader;
    std::unique_ptr<plume::RenderShader> stretch_hdr_shader;
    std::unique_ptr<plume::RenderPipeline> pipeline;
    std::unique_ptr<plume::RenderPipeline> rcas_pipeline;
    std::unique_ptr<plume::RenderPipeline> stretch_pipeline;
  };
  Output outputs_[2];
  // FSR1's pipelines are wanted: mcla_gpu_fsr was on at Initialize, or a frame asked for them since.
  // From then on BuildOutput makes the RCAS of a set with the rest of it.
  bool fsr_wanted_ = false;
  // The background build of them: its result (written by the worker, taken after Collect), which
  // pieces it was asked for, and whether it failed (then FSR1 stays off this session).
  struct FsrMade {
    std::unique_ptr<plume::RenderPipeline> ramp;
    std::unique_ptr<plume::RenderPipeline> easu;
    std::unique_ptr<plume::RenderPipeline> rcas_offscreen;
    std::unique_ptr<plume::RenderPipeline> rcas;  // for the set `rcas_hdr`
    bool rcas_hdr = false;
    bool shared = false;  // ramp, easu and rcas_offscreen were asked for
    bool failed = false;
    uint64_t ns = 0;
  };
  BackgroundBuild fsr_build_;
  FsrMade fsr_made_;
  bool fsr_failed_ = false;
  // The set in use (set by UseOutput; owned by outputs_).
  plume::RenderPipeline* pipeline_ = nullptr;          // present into the back buffer
  plume::RenderPipeline* rcas_pipeline_ = nullptr;     // RCAS into the back buffer
  plume::RenderPipeline* stretch_pipeline_ = nullptr;  // the bilinear stretch into the back buffer
  std::array<HostImage, kMaxFsrPasses + 2> chain_;
  // kRamped: present_ps 1:1 into ramped_ (R32G32B32A32_FLOAT, which holds the
  // table's values exactly, so the stretch mixes the same numbers as before).
  std::unique_ptr<plume::RenderPipeline> ramped_pipeline_;
  HostImage ramped_;
  bool hdr_ = false;    // the back buffer is HDR10 (the set in use)
  HdrLevels hdr_levels_;
  HdrScene* hdr_scene_ = nullptr;
  // Prepare bound the HdrScene's image: its codes may exceed 1 (kHdrFlagExtendedCodes).
  bool extended_ = false;
  // ... and it is the float scene (HDR stage 3): the table is read between its entries.
  bool interpolated_ = false;
  // ... and it is the frame layers themselves, summed by the passes that read them
  // (kHdrFlagComposeLayers): source_slot_ is the scene, layers_ui_slot_ the UI layer.
  bool layers_inline_ = false;
  uint32_t layers_ui_slot_ = 0;
  float layers_ui_alpha_ = 1.0f;  // ... and the HUD fade of that frame (HdrScene::Layers::ui_alpha)
  // hdr.h kHdrFlagExtendedCodes / kHdrFlagInterpolatedCodes / kHdrFlagComposeLayers for the image
  // Prepare bound.
  uint32_t CodeFlags() const {
    return extended_ ? (kHdrFlagExtendedCodes | (interpolated_ ? kHdrFlagInterpolatedCodes : 0u) |
                        (layers_inline_ ? kHdrFlagComposeLayers : 0u))
                     : 0u;
  }
  // Push::ui of a pass that reads source_slot_.
  uint32_t LayersUi() const { return layers_inline_ ? layers_ui_slot_ : 0u; }
  // Push::ui_alpha of a pass that reads source_slot_.
  float LayersAlpha() const { return layers_inline_ ? layers_ui_alpha_ : 1.0f; }
  Route route_ = Route::kBilinear;
  uint32_t final_ = 0;  // the chain_ entry Draw reads
  float sharpness_ = 1.0f;
  Fit fit_;             // Prepare's letterbox
  double display_aspect_ = 0.0;  // SetDisplayAspect
  double frame_aspect_ = 0.0;    // SetFrameAspect
  // What the log said last (a line when the route or the sizes change).
  std::string reported_route_;
  std::unique_ptr<plume::RenderTexture> ramp_texture_;
  std::unique_ptr<plume::RenderTextureView> ramp_view_;
  uint32_t ramp_slot_ = 0xFFFFFFFFu;
  plume::RenderTextureLayout ramp_layout_ = plume::RenderTextureLayout::UNKNOWN;

  // The last guest present.
  bool have_front_ = false;
  uint32_t front_dwords_[6] = {};  // the fetch as the Swap builds it, host order
  std::array<uint8_t, guest::kGammaRampBytes> ramp_bytes_{};
  bool ramp_dirty_ = false;
  bool ramp_written_ = false;
  // Bound by Prepare for Draw.
  uint32_t source_slot_ = 0;
  uint32_t source_width_ = 0;
  uint32_t source_height_ = 0;
  uint32_t source_gap_ = 0;  // PrepareImage's gap; 0 after a Prepare
  bool source_ready_ = false;

  // The front buffer Prepare bound last (the frame layers' picture test, frame generation).
  TextureKey front_key_;
  bool front_key_valid_ = false;
  // PrepareImage is on: PrepareFsr says nothing of the route it takes.
  bool quiet_route_ = false;

  bool reported_unreadable_ = false;
  bool reported_zero_ramp_ = false;
  bool reported_signs_ = false;

  struct Stats {
    uint64_t guest_presents = 0;
    uint64_t drawn = 0;
    uint64_t from_memory = 0;  // front buffer not from a resolve product
    uint64_t ramp_writes = 0;
    uint64_t fsr = 0;          // presents through FSR1 (stretched ones among them)
    uint64_t fsr_stretched = 0;
    uint64_t fsr_failed = 0;   // FSR1 asked, an intermediate could not be made
    uint64_t fsr_pending = 0;  // FSR1 asked before the background build made its pipelines
    uint64_t ramped = 0;       // scaled presents with the table applied first (kRamped)
    uint64_t ramped_failed = 0;  // ramped_ could not be made: the table per texel read
  };
  Stats stats_;
};

}  // namespace mcla::gpu

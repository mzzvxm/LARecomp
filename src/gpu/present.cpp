// MCLA GPU renderer -- the guest's front buffer on the window. See present.h.
//
// The fetch the Swap builds and the gamma table it programs were read in the
// IDB (sub_82419E98, sub_82426028, sub_82416000, sub_82426CF0, sub_82426B68;
//). The table's use per 8-bit value follows Xenia's
// apply_gamma_table.xesli (Copyright Ben Vanik and the Xenia authors,
// BSD-3-Clause). The FSR1 chain follows the ReXGlue SDK's
// presenter (derived from Xenia, BSD-3-Clause; src/ui/presenter.cpp, the
// GuestOutputPaintFlow of present_effect = "fsr"): EASU in steps of at most 2x
// per axis, RCAS 1:1, a bilinear stretch for what is left.

#include "present.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "constants.h"
#include "descriptors.h"
#include "device.h"
#include "frame.h"
#include "host_passes.h"
#include "hdr_scene.h"
#include "host_shaders.h"
#include "mc_engine/display/frame_fit.h"
#include "pass_timing.h"
#include "split.h"
#include "textures.h"
#include "upload.h"


namespace mcla::gpu {

namespace {

// The FSR1 intermediates: float16 keeps the table's 10 bits (Plume has no
// 10:10:10:2) and is a colour target every Vulkan device must support.
constexpr plume::RenderFormat kIntermediateFormat = plume::RenderFormat::R16G16B16A16_FLOAT;
// The scaled bilinear present's table pass writes the table's own values
// (10-bit numbers / 1023 as 32-bit floats): only a 32-bit float target keeps
// them exactly, so the stretch after it gives the same pixels as the table
// applied per texel read.
constexpr plume::RenderFormat kRampedFormat = plume::RenderFormat::R32G32B32A32_FLOAT;

// The before/after split (split.h) for the dither: the draw that writes the picture into the back buffer, in two parts of one scissor each,
// the left one with the dither's code size and the right one with 0. The dither is a function of the pixel's position alone, so every pixel
// comes out as it would from one draw with or without the dither, and the pixels are the same ones. `push` is any of the passes' push
// structs that has a dither_lsb; (x, y, w, h) is the picture's rectangle in the back buffer.
template <typename PushT>
void DrawDitherSplit(plume::RenderCommandList* list, PushT& push, uint32_t x, uint32_t y, uint32_t w,
                     uint32_t h, double position, float dither_lsb) {
  const split::Spans spans = split::SpansOf(position, w);
  const uint32_t cut = x + spans.effect;
  struct Part {
    uint32_t from;
    uint32_t to;
    float lsb;
  };
  const Part parts[2] = {{x, cut, dither_lsb}, {cut, x + w, 0.0f}};
  for (const Part& part : parts) {
    if (part.to <= part.from) {
      continue;
    }
    const plume::RenderRect scissor(int32_t(part.from), int32_t(y), int32_t(part.to),
                                    int32_t(y + h));
    list->setScissors(&scissor, 1);
    push.dither_lsb = part.lsb;
    list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    list->drawInstanced(3, 1, 0, 0);
  }
}

}  // namespace

PresentPass::~PresentPass() {
  Shutdown();
}

bool PresentPass::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap,
                             UploadRing& upload, HostPasses& passes, TextureCache& textures,
                             PassTiming& pass_timing, plume::RenderFormat target_format,
                             bool hdr) {
  device_ = &device;
  frames_ = &frames;
  heap_ = &heap;
  upload_ = &upload;
  passes_ = &passes;
  textures_ = &textures;
  pass_timing_ = &pass_timing;
  const HostShaderBlob blob = PresentPixelShader();
  shader_ = passes.CreateShader(blob.data, blob.size, blob.name);
  if (!shader_) {
    return false;
  }
  // The SDR shader stays for the intermediates (FSR1's table pass, the scaled present's).
  ramp_texture_ = device.CreateTexture(
      plume::RenderTextureDesc::Texture2D(256, 1, 1, plume::RenderFormat::R32G32B32A32_FLOAT),
      "display gamma table");
  if (!ramp_texture_) {
    return false;
  }
  plume::RenderTextureViewDesc view =
      plume::RenderTextureViewDesc::Texture2D(plume::RenderFormat::R32G32B32A32_FLOAT);
  view.mipLevels = 1;
  ramp_view_ = device.CreateTextureView(*ramp_texture_, view, "display gamma table");
  if (!ramp_view_) {
    return false;
  }
  ramp_slot_ = heap.AllocateTexture(*ramp_texture_, *ramp_view_);
  if (ramp_slot_ == kInvalidBindlessSlot) {
    return false;
  }
  // FSR1: the table applied 1:1 by the present's own shader, EASU
  // and RCAS, and the stretch without the table.
  const HostShaderBlob easu = FsrEasuPixelShader();
  const HostShaderBlob rcas = FsrRcasPixelShader();
  const HostShaderBlob stretch = PresentStretchPixelShader();
  easu_shader_ = passes.CreateShader(easu.data, easu.size, easu.name);
  rcas_shader_ = passes.CreateShader(rcas.data, rcas.size, rcas.name);
  stretch_shader_ = passes.CreateShader(stretch.data, stretch.size, stretch.name);
  if (!easu_shader_ || !rcas_shader_ || !stretch_shader_) {
    return false;
  }
  // Their pipelines are made now only when FSR1 is on now, so that its first frame is as it was
  // when they were always made here; otherwise the first frame that would use FSR1 has them made
  // on a worker thread (FsrPipelinesReady).
  fsr_wanted_ = larecomp::settings::mcla_gpu_fsr.Get();
  if (fsr_wanted_) {
    ramp_pipeline_ = passes.CreatePipeline(*shader_, kIntermediateFormat, "fsr1 gamma table");
    easu_pipeline_ = passes.CreatePipeline(*easu_shader_, kIntermediateFormat, "fsr1 easu");
    rcas_offscreen_pipeline_ =
        passes.CreatePipeline(*rcas_shader_, kIntermediateFormat, "fsr1 rcas (intermediate)");
    if (!ramp_pipeline_ || !easu_pipeline_ || !rcas_offscreen_pipeline_) {
      return false;
    }
  }
  // The passes that write the back buffer: the HDR10 variants when it is HDR10.
  if (!BuildOutput(target_format, hdr)) {
    return false;
  }
  UseOutput(hdr);
  // The scaled bilinear present's table pass (kRamped). Without it the
  // present applies the table per texel read, as before.
  ramped_pipeline_ = passes.CreatePipeline(*shader_, kRampedFormat, "present gamma table");
  // The SDK presenter's output effects belong to that presenter, which this
  // mode replaces; the renderer has its own FSR1 (mcla_gpu_fsr).
  const std::string effect = larecomp::cvar::GetFlagByName("present_effect");
  if (!effect.empty() && effect != "bilinear") {
    REXLOG_WARN("[gpu] present: present_effect = \"{}\" belongs to the SDK presenter, which this "
                "mode replaces; it does nothing here. This renderer's FSR1 is mcla_gpu_fsr "
                "(now {})",
                effect, larecomp::settings::mcla_gpu_fsr.Get() ? "on" : "off");
  }
  return true;
}

bool PresentPass::BuildOutput(plume::RenderFormat target_format, bool hdr) {
  Output& out = outputs_[hdr ? 1 : 0];
  if (out.built) {
    return true;
  }
  if (!passes_ || !shader_ || !rcas_shader_ || !stretch_shader_) {
    return false;
  }
  HostPasses& passes = *passes_;
  Output made;
  if (hdr) {
    const HostShaderBlob hdr_blob = PresentHdrPixelShader();
    const HostShaderBlob rcas_hdr = FsrRcasHdrPixelShader();
    const HostShaderBlob stretch_hdr = PresentStretchHdrPixelShader();
    made.hdr_shader = passes.CreateShader(hdr_blob.data, hdr_blob.size, hdr_blob.name);
    made.rcas_hdr_shader = passes.CreateShader(rcas_hdr.data, rcas_hdr.size, rcas_hdr.name);
    made.stretch_hdr_shader =
        passes.CreateShader(stretch_hdr.data, stretch_hdr.size, stretch_hdr.name);
    if (!made.hdr_shader || !made.rcas_hdr_shader || !made.stretch_hdr_shader) {
      return false;
    }
  }
  made.pipeline = passes.CreatePipeline(hdr ? *made.hdr_shader : *shader_, target_format,
                                        "present front buffer");
  // The two that write the back buffer besides the present are the HDR10 variants when it is
  // HDR10; RCAS into an intermediate stays SDR. RCAS is FSR1's alone: made here only once FSR1 is
  // wanted (fsr_wanted_), else by its background build (FsrPipelinesReady). Not after that build
  // failed (fsr_failed_): FSR1 is dead for the session, and a set that lacks its RCAS must not
  // make the HDR/SDR switch fail for it.
  const bool want_rcas = fsr_wanted_ && !fsr_failed_;
  if (want_rcas) {
    made.rcas_pipeline = passes.CreatePipeline(hdr ? *made.rcas_hdr_shader : *rcas_shader_,
                                               target_format, "fsr1 rcas");
  }
  made.stretch_pipeline = passes.CreatePipeline(
      hdr ? *made.stretch_hdr_shader : *stretch_shader_, target_format, "fsr1 stretch");
  if (!made.pipeline || (want_rcas && !made.rcas_pipeline) || !made.stretch_pipeline) {
    return false;
  }
  made.format = target_format;
  made.built = true;
  out = std::move(made);
  return true;
}

void PresentPass::UseOutput(bool hdr) {
  Output& out = outputs_[hdr ? 1 : 0];
  if (!out.built) {
    return;
  }
  hdr_ = hdr;
  pipeline_ = out.pipeline.get();
  rcas_pipeline_ = out.rcas_pipeline.get();
  stretch_pipeline_ = out.stretch_pipeline.get();
}

void PresentPass::Shutdown() {
  // The background build's job names the shaders below: it ends first.
  fsr_build_.Join();
  fsr_made_ = FsrMade{};
  fsr_wanted_ = false;
  fsr_failed_ = false;
  // The GPU is idle and the heap goes later: the slots are not handed back.
  for (HostImage& image : chain_) {
    image = HostImage{};
  }
  ramped_ = HostImage{};
  ramped_pipeline_.reset();
  pipeline_ = nullptr;
  rcas_pipeline_ = nullptr;
  stretch_pipeline_ = nullptr;
  sdr_rgb10_pipeline_.reset();
  for (Output& out : outputs_) {
    out = Output{};
  }
  rcas_offscreen_pipeline_.reset();
  easu_pipeline_.reset();
  ramp_pipeline_.reset();
  stretch_shader_.reset();
  rcas_shader_.reset();
  easu_shader_.reset();
  shader_.reset();
  ramp_view_.reset();
  ramp_texture_.reset();
  ramp_slot_ = kInvalidBindlessSlot;
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  upload_ = nullptr;
  passes_ = nullptr;
  textures_ = nullptr;
  pass_timing_ = nullptr;
}

void PresentPass::OnGuestPresent(const PresentRecord& r) {
  ++stats_.guest_presents;
  if (r.flags & (kPresentFrontBufferUnreadable | kPresentSwapControlUnreadable)) {
    if (!reported_unreadable_) {
      reported_unreadable_ = true;
      REXLOG_ERROR("[gpu] present: the front buffer {:#010x} or the device's swap control could "
                   "not be read (flags {:#x}); the last front buffer stays on screen (reported "
                   "once)",
                   r.front_buffer, r.flags);
    }
  } else if (r.front_buffer != 0) {
    // The fetch D3DDevice_Swap builds from the texture's header.
    uint32_t d[6];
    for (uint32_t i = 0; i < 6; ++i) {
      d[i] = LoadBe32(r.front_buffer_header + guest::kTextureFetchOffset + 4 * i);
    }
    uint32_t format = d[1] & 0x3F;
    if (format == 50) {
      format = 6;  // k_8_8_8_8_AS_16_16_16_16 -> k_8_8_8_8
    } else if (format == 7) {
      format = 54;  // k_2_10_10_10 -> k_2_10_10_10_AS_16_16_16_16
    }
    d[1] = (d[1] & ~0x3Fu) | format;
    const uint32_t control = r.swap_control;
    d[0] = (d[0] & 0xFFFFFC03u) | ((control >> 7) & 0x3FCu);  // signs
    d[3] = (d[3] & 0xFFFFE000u) | ((control >> 17) & 0x1FFEu) |  // swizzle
           ((control & 0x20000u) != 0 ? 1u : 0u);              // num_format
    std::memcpy(front_dwords_, d, sizeof(d));
    have_front_ = true;
  }
  if (!(r.flags & kPresentGammaRampUnreadable) &&
      std::memcmp(ramp_bytes_.data(), r.gamma_ramp, ramp_bytes_.size()) != 0) {
    std::memcpy(ramp_bytes_.data(), r.gamma_ramp, ramp_bytes_.size());
    ramp_dirty_ = true;
  }
}

bool PresentPass::GreenGammaTable(float out[256]) const {
  bool zero = true;
  for (uint8_t b : ramp_bytes_) {
    zero &= b == 0;
  }
  if (zero) {
    return false;
  }
  // As Prepare writes the table texture: 16-bit big-endian entries holding 10 bits in their top.
  for (uint32_t i = 0; i < 256; ++i) {
    const uint8_t* entry = ramp_bytes_.data() + 1 * 512 + i * 2;
    out[i] = float((uint32_t(entry[0]) << 8 | entry[1]) >> 6) / 1023.0f;
  }
  return true;
}

void PresentPass::Prepare(plume::RenderCommandList* list, uint32_t slot, uint32_t width,
                          uint32_t height) {
  source_ready_ = false;
  source_gap_ = 0;  // the front buffer is a resolve product: no gap
  front_key_valid_ = false;
  quiet_route_ = false;
  route_ = Route::kBilinear;
  if (ramp_dirty_ || !ramp_written_) {
    bool zero = true;
    for (uint8_t b : ramp_bytes_) {
      zero &= b == 0;
    }
    {
      if (zero && !reported_zero_ramp_ && stats_.guest_presents > 0) {
        reported_zero_ramp_ = true;
        REXLOG_WARN("[gpu] present: the device's gamma table is all zero (not built yet); the "
                    "identity is used until it is (reported once)");
      }
      float texels[256][4];
      for (uint32_t i = 0; i < 256; ++i) {
        for (uint32_t c = 0; c < 3; ++c) {
          if (zero) {
            texels[i][c] = float(i) / 255.0f;
          } else {
            const uint8_t* entry = ramp_bytes_.data() + c * 512 + i * 2;
            const uint32_t value = (uint32_t(entry[0]) << 8 | entry[1]) >> 6;
            texels[i][c] = float(value) / 1023.0f;
          }
        }
        texels[i][3] = 1.0f;
      }
      const UploadSpan span = upload_->Allocate(slot, sizeof(texels), kTextureCopyOffsetAlignment);
      if (span) {
        std::memcpy(span.cpu, texels, sizeof(texels));
        if (ramp_layout_ != plume::RenderTextureLayout::COPY_DEST) {
          list->barriers(plume::RenderBarrierStage::COPY,
                         plume::RenderTextureBarrier(ramp_texture_.get(),
                                                     plume::RenderTextureLayout::COPY_DEST));
        }
        list->copyTextureRegion(
            plume::RenderTextureCopyLocation::Subresource(ramp_texture_.get()),
            plume::RenderTextureCopyLocation::PlacedFootprint(
                span.buffer, plume::RenderFormat::R32G32B32A32_FLOAT, 256, 1, 1, 256,
                span.offset));
        list->barriers(plume::RenderBarrierStage::GRAPHICS,
                       plume::RenderTextureBarrier(ramp_texture_.get(),
                                                   plume::RenderTextureLayout::SHADER_READ));
        ramp_layout_ = plume::RenderTextureLayout::SHADER_READ;
        ramp_written_ = true;
        ramp_dirty_ = false;
        ++stats_.ramp_writes;
      } else {
        REXLOG_ERROR("[gpu] present: no upload memory for the gamma table");
      }
    }
  }
  if (!have_front_ || !ramp_written_) {
    return;
  }
  const TextureFetch fetch = ReadTextureFetch(front_dwords_);
  if (!fetch.is_texture) {
    if (!reported_unreadable_) {
      reported_unreadable_ = true;
      REXLOG_ERROR("[gpu] present: the front buffer's fetch is not a texture (reported once)");
    }
    return;
  }
  if ((fetch.signs[0] | fetch.signs[1] | fetch.signs[2] | fetch.signs[3]) != 0 &&
      !reported_signs_) {
    reported_signs_ = true;
    REXLOG_ERROR("[gpu] present: the Swap gives the front buffer signs {}{}{}{}; they are not "
                 "applied (MCLA's swap control has none; reported once)",
                 fetch.signs[0], fetch.signs[1], fetch.signs[2], fetch.signs[3]);
  }
  textures_->Sync();
  const TextureCache::Binding bound = textures_->Bind2D(fetch, Scale::None(), list);
  if (!bound.from_product) {
    ++stats_.from_memory;
  }
  source_slot_ = bound.slot & ~kTextureGammaBit;
  // The pass reads texels: a resolve product made at the internal resolution
  // scale holds the guest's size times it.
  source_width_ = bound.scale.Edge(fetch.key.width);
  source_height_ = bound.scale.Edge(fetch.key.height);
  source_ready_ = true;
  front_key_ = fetch.key;
  front_key_valid_ = true;
  // A frame that kept its UI as a layer (HDR10): the scene and the UI composed in the game's
  // code values, in float, where the front buffer would be read.
  extended_ = false;
  interpolated_ = false;
  layers_inline_ = false;
  layers_ui_slot_ = 0;
  layers_ui_alpha_ = 1.0f;
  HdrScene::Layers layers;
  if (hdr_scene_ == nullptr || !hdr_scene_->Select(fetch.key, source_width_, source_height_,
                                                    &layers)) {
    PrepareRoute(list, width, height);
    return;
  }
  const uint32_t front_slot = source_slot_;
  extended_ = true;
  // The float scene (HDR stage 3) reads the table between its entries.
  interpolated_ = layers.float_scene;
  bool route_done = false;
  if (hdr_scene_->ComposeInPresent()) {
    // The passes that read the frame 1:1 add the UI layer to the scene themselves: no float image.
    source_slot_ = layers.scene_slot();
    source_gap_ = layers.gap();
    layers_inline_ = true;
    layers_ui_slot_ = layers.ui_slot();
    layers_ui_alpha_ = layers.ui_alpha;  // the HUD fade: the same factor the compose pass would get
    PrepareRoute(list, width, height);
    route_done = true;
    // The present at 1:1 reads one texel a pixel: the sum in place. FSR1's and the scaled present's
    // table passes were 1:1 as well. A bilinear present that scales (or stretches to the display's
    // aspect) reads four texels of each pixel: those four sums are dearer than the image, which
    // is then made after all (the route's own decisions hold: they depend on the sizes only).
    if (route_ != Route::kBilinear || (fit_.w == source_width_ && fit_.h == source_height_)) {
      hdr_scene_->NoteInline(layers);
      return;
    }
    layers_inline_ = false;
    layers_ui_slot_ = 0;
    layers_ui_alpha_ = 1.0f;
    source_gap_ = 0;
  }
  if (hdr_scene_->Compose(list, layers, source_width_, source_height_)) {
    source_slot_ = hdr_scene_->slot();
    interpolated_ = hdr_scene_->scene_is_float();
  } else {
    // The image could not be made: the front buffer, as it is without layers.
    source_slot_ = front_slot;
    extended_ = false;
    interpolated_ = false;
  }
  if (!route_done) {
    PrepareRoute(list, width, height);
  }
}

void PresentPass::PrepareImage(plume::RenderCommandList* list, uint32_t width, uint32_t height,
                               const HostImage& image, bool interpolated, uint32_t gap) {
  source_ready_ = false;
  front_key_valid_ = false;
  route_ = Route::kBilinear;
  if (!ramp_written_ || !image.texture || image.slot == kInvalidBindlessSlot) {
    return;
  }
  source_slot_ = image.slot;
  source_width_ = image.width;
  source_height_ = image.height;
  source_gap_ = gap;
  source_ready_ = true;
  extended_ = true;
  interpolated_ = interpolated;
  layers_inline_ = false;  // an image of the sum (Frame generation's), not the layers
  layers_ui_slot_ = 0;
  layers_ui_alpha_ = 1.0f;
  quiet_route_ = true;
  PrepareRoute(list, width, height);
  quiet_route_ = false;
}

void PresentPass::PrepareRoute(plume::RenderCommandList* list, uint32_t width, uint32_t height) {
  fit_ = FitOf(source_width_, source_height_, width, height, display_aspect_, frame_aspect_);
  if (larecomp::settings::mcla_gpu_fsr.Get()) {
    PrepareFsr(list, fit_);
  } else if (!quiet_route_ && !reported_route_.empty()) {
    reported_route_.clear();
    REXLOG_INFO("[gpu] present: FSR1 off (mcla_gpu_fsr); bilinear present");
  }
  if (route_ == Route::kBilinear) {
    PrepareRamped(list);
  }
}

void PresentPass::PrepareRamped(plume::RenderCommandList* list) {
  // At 1:1 every back buffer pixel reads one texel (present_ps): nothing to
  // gain. Scaled, each reads four, and each of those three table entries:
  // 16 fetches a pixel against 4 for the table pass and 4 (of 32-bit float
  // texels) for the stretch. The table pass costs about as much as that
  // saves until the letterbox has some 3 times the source's pixels (an
  // integrated Radeon, 1280x720 source: 1920x1080 draw 1.09 ms against 0.39 +
  // 0.75; 2880x1620 2.32 against 0.55 + 1.37), so smaller stretches keep
  // the single pass.
  if (!ramped_pipeline_ || fit_.w == 0 || fit_.h == 0 ||
      uint64_t(fit_.w) * fit_.h < 3ull * source_width_ * source_height_) {
    return;
  }
  if (!passes_->EnsureOutputImage(output_fallback::Kind::kTarget, ramped_, source_width_, source_height_, kRampedFormat,
                            "present gamma table")) {
    ++stats_.ramped_failed;
    return;
  }
  pass_timing_->Mark(list, "present gamma table");
  Push push{};
  push.source = source_slot_;
  push.ramp = ramp_slot_;
  push.source_width = source_width_;
  push.source_height = source_height_;
  push.scale_x = 1.0f;
  push.scale_y = 1.0f;
  push.hdr_flags = CodeFlags();
  push.gap = source_gap_;
  push.ui = LayersUi();
  push.ui_alpha = LayersAlpha();
  passes_->DrawInto(list, ramped_, ramped_pipeline_.get(), &push, sizeof(push));
  route_ = Route::kRamped;
  ++stats_.ramped;
}

void PresentPass::Draw(plume::RenderCommandList* list, uint32_t width, uint32_t height) {
  if (route_ == Route::kBilinear) {
    if (RecordDraw(list, width, height, display_aspect_, frame_aspect_, DitherLsb())) {
      ++stats_.drawn;
    }
    return;
  }
  if (route_ == Route::kRamped) {
    // The same bilinear stretch, of texels the table was already applied to.
    // (the gap was dealt with by the table pass)
    RecordFitted(list, stretch_pipeline_, ramped_.slot, ramped_.width, ramped_.height, fit_, 0,
                 DitherLsb());
    ++stats_.drawn;
    return;
  }
  const HostImage& image = chain_[final_];
  if (fit_.w == 0 || fit_.h == 0) {
    return;
  }
  if (route_ == Route::kFsrStretch) {
    RecordFitted(list, stretch_pipeline_, image.slot, image.width, image.height, fit_, 0,
                 DitherLsb());
  } else {
    // RCAS 1:1 from the last EASU pass into the letterbox.
    pass_timing_->Mark(list, "fsr1 rcas");
    const plume::RenderViewport viewport{float(fit_.x), float(fit_.y), float(fit_.w),
                                         float(fit_.h)};
    list->setViewports(&viewport, 1);
    const plume::RenderRect scissor(int32_t(fit_.x), int32_t(fit_.y), int32_t(fit_.x + fit_.w),
                                    int32_t(fit_.y + fit_.h));
    list->setScissors(&scissor, 1);
    passes_->Bind(list);
    list->setPipeline(rcas_pipeline_);
    RcasPush push{};
    push.source = image.slot;
    push.sharpness = sharpness_;
    push.output_x = int32_t(fit_.x);
    push.output_y = int32_t(fit_.y);
    push.input_max_x = int32_t(image.width) - 1;
    push.input_max_y = int32_t(image.height) - 1;
    push.hdr_white = hdr_levels_.white;
    push.hdr_peak = hdr_levels_.peak;
    push.hdr_knee = hdr_levels_.knee;
    push.hdr_flags = hdr_levels_.flags;
    const float dither_lsb = DitherLsb();
    const std::optional<double> cut = dither_lsb > 0.0f
                                          ? split::PositionFor(split::kEffectDither)
                                          : std::optional<double>();
    if (cut) {
      DrawDitherSplit(list, push, fit_.x, fit_.y, fit_.w, fit_.h, *cut, dither_lsb);
    } else {
      push.dither_lsb = dither_lsb;
      list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
      list->drawInstanced(3, 1, 0, 0);
    }
  }
  ++stats_.drawn;
}

bool PresentPass::BuildSdrTransport(PresentOutput output, plume::RenderFormat target_format) {
  if (output == PresentOutput::kSdrPaperWhite) {
    return BuildOutput(target_format, true);
  }
  if (output != PresentOutput::kSdrRgb10 || sdr_rgb10_pipeline_) {
    return true;
  }
  if (!passes_ || !stretch_shader_) {
    return false;
  }
  sdr_rgb10_pipeline_ = passes_->CreatePipeline(*stretch_shader_, target_format, "present SDR RGB10A2");
  return sdr_rgb10_pipeline_ != nullptr;
}

void PresentPass::DrawSdrTransport(plume::RenderCommandList& list, const HostImage& sdr,
                                   PresentOutput output, float white) const {
  const bool pq = UsesHdr10(output);
  const auto& pipeline = pq ? outputs_[1].stretch_pipeline : sdr_rgb10_pipeline_;
  if (!passes_ || !pipeline) {
    return;
  }
  const plume::RenderViewport viewport{0.0f, 0.0f, float(sdr.width), float(sdr.height)};
  const plume::RenderRect scissor(0, 0, int32_t(sdr.width), int32_t(sdr.height));
  list.setViewports(&viewport, 1);
  list.setScissors(&scissor, 1);
  passes_->Bind(&list);
  list.setPipeline(pipeline.get());
  Push push{};
  push.source = sdr.slot;
  push.source_width = sdr.width;
  push.source_height = sdr.height;
  push.scale_x = push.scale_y = 1.0f;
  // The SDR stretch loads the final 8-bit RGB codes one-to-one with dither disabled. The
  // HDR stretch decodes sRGB and encodes PQ, with equal knee and peak skipping the shoulder.
  if (pq) {
    push.hdr_white = push.hdr_peak = push.hdr_knee = white;
  }
  list.setGraphicsPushConstants(0, &push, 0, sizeof(push));
  list.drawInstanced(3, 1, 0, 0);
}

void PresentPass::DrawUnscaled(plume::RenderCommandList* list) {
  if (hdr_) {
    // pipeline_ writes PQ code values for an HDR10 back buffer; the probe's target is 8-bit SDR
    // (and the probe stays off with an HDR10 chain, FlickerProbe::Initialize).
    return;
  }
  // The probe compares the picture with the guest's frames: no dither.
  RecordDraw(list, source_width_, source_height_, 0.0, 0.0, 0.0f);
}

float PresentPass::DitherLsb() const {
  if (!larecomp::settings::mcla_gpu_present_dither.Get()) {
    return 0.0f;
  }
  // The format of the back buffer the set in use writes (BuildOutput made it for that swap chain).
  switch (outputs_[hdr_ ? 1 : 0].format) {
    case plume::RenderFormat::B8G8R8A8_UNORM:
    case plume::RenderFormat::R8G8B8A8_UNORM:
      return 1.0f / 255.0f;
    case plume::RenderFormat::R10G10B10A2_UNORM:
      return 1.0f / 1023.0f;
    default:
      return 0.0f;  // a float target keeps what it is given
  }
}

PresentPass::Fit PresentPass::FitOf(uint32_t source_width, uint32_t source_height,
                                    uint32_t width, uint32_t height, double aspect,
                                    double frame_aspect) {
  // The shape the picture is shown in: the source's own, or the one asked for (the source is then
  // stretched sideways to it), in the window or, with the ASPECT RATIO setting, in its frame.
  const mc::frame::Rect r =
      mc::frame::PlaceSource(source_width, source_height, width, height, aspect, frame_aspect);
  return Fit{r.x, r.y, r.w, r.h};
}

bool PresentPass::RecordDraw(plume::RenderCommandList* list, uint32_t width, uint32_t height,
                             double aspect, double frame_aspect, float dither_lsb) {
  if (!source_ready_ || width == 0 || height == 0 || source_width_ == 0 || source_height_ == 0) {
    return false;
  }
  RecordFitted(list, pipeline_, source_slot_, source_width_, source_height_,
               FitOf(source_width_, source_height_, width, height, aspect, frame_aspect), source_gap_,
               dither_lsb);
  return true;
}

void PresentPass::RecordFitted(plume::RenderCommandList* list, plume::RenderPipeline* pipeline,
                               uint32_t source, uint32_t source_width, uint32_t source_height,
                               const Fit& fit, uint32_t gap, float dither_lsb) {
  const plume::RenderViewport viewport{float(fit.x), float(fit.y), float(fit.w), float(fit.h)};
  list->setViewports(&viewport, 1);
  const plume::RenderRect scissor(int32_t(fit.x), int32_t(fit.y), int32_t(fit.x + fit.w),
                                  int32_t(fit.y + fit.h));
  list->setScissors(&scissor, 1);
  passes_->Bind(list);
  list->setPipeline(pipeline);
  Push push{};
  push.source = source;
  push.ramp = ramp_slot_;
  push.source_width = source_width;
  push.source_height = source_height;
  push.origin_x = float(fit.x);
  push.origin_y = float(fit.y);
  push.scale_x = float(source_width) / float(fit.w);
  push.scale_y = float(source_height) / float(fit.h);
  push.hdr_white = hdr_levels_.white;
  push.hdr_peak = hdr_levels_.peak;
  push.hdr_knee = hdr_levels_.knee;
  push.hdr_flags = hdr_levels_.flags | CodeFlags();
  push.gap = gap;
  // The layers' slot and the HUD fade go in before the split: its two draws send the same push.
  push.ui = LayersUi();
  push.ui_alpha = LayersAlpha();
  // The before/after split (split.h, mcla_gpu_split): the dither only left of it. Off (the default), or a pass with no dither: the one draw.
  if (dither_lsb > 0.0f) {
    if (const std::optional<double> cut = split::PositionFor(split::kEffectDither)) {
      DrawDitherSplit(list, push, fit.x, fit.y, fit.w, fit.h, *cut, dither_lsb);
      return;
    }
  }
  push.dither_lsb = dither_lsb;
  list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  list->drawInstanced(3, 1, 0, 0);
}

// ---------------------------------------------------------------------------
// FSR1
// ---------------------------------------------------------------------------

void PresentPass::PrepareFsr(plume::RenderCommandList* list, const Fit& fit) {
  // Only an upscale on both axes: EASU is an upscaler, and the letterbox keeps
  // the aspect, so one axis up and the other not is rounding.
  if (fit.w <= source_width_ || fit.h <= source_height_) {
    const std::string route = std::format("bilinear {}x{} -> {}x{}", source_width_,
                                          source_height_, fit.w, fit.h);
    if (!quiet_route_ && route != reported_route_) {
      reported_route_ = route;
      REXLOG_INFO("[gpu] present: FSR1 on, not used: the letterbox {}x{} is not larger than the "
                  "front buffer {}x{} on both axes; bilinear present",
                  fit.w, fit.h, source_width_, source_height_);
    }
    return;
  }
  // The pipelines of FSR1 when it was off at start: until the worker has made them, the bilinear
  // route (the one a frame takes when FSR1 is off).
  if (!FsrPipelinesReady()) {
    ++stats_.fsr_pending;
    return;
  }
  // The sizes: the source, then each EASU pass at most 2x per axis.
  const uint32_t max_passes =
      std::clamp<uint32_t>(uint32_t(larecomp::settings::mcla_gpu_fsr_max_passes.Get()), 1u, kMaxFsrPasses);
  uint32_t passes = 0;
  uint32_t w = source_width_;
  uint32_t h = source_height_;
  if (!EnsureIntermediate(0, w, h)) {
    ++stats_.fsr_failed;
    return;
  }
  while (passes < max_passes && (w < fit.w || h < fit.h)) {
    w = std::min(w * 2, fit.w);
    h = std::min(h * 2, fit.h);
    ++passes;
    if (!EnsureIntermediate(passes, w, h)) {
      ++stats_.fsr_failed;
      return;
    }
  }
  const bool stretch = w != fit.w || h != fit.h;
  if (stretch && !EnsureIntermediate(passes + 1, w, h)) {
    ++stats_.fsr_failed;
    return;
  }
  sharpness_ = float(std::exp2(-larecomp::settings::mcla_gpu_fsr_sharpness.Get()));
  const std::string route =
      std::format("fsr1 {}x{} -> {}x{}, {} EASU pass{}{}", source_width_, source_height_, fit.w,
                  fit.h, passes, passes == 1 ? "" : "es",
                  stretch ? std::format(" to {}x{} then bilinear", w, h) : std::string());
  if (!quiet_route_ && route != reported_route_) {
    reported_route_ = route;
    REXLOG_INFO("[gpu] present: {}, RCAS sharpness {:.3f}", route, sharpness_);
  }
  // The table, 1:1 into chain_[0]: the present's own pass.
  pass_timing_->Mark(list, "fsr1 gamma table");
  {
    Push push{};
    push.source = source_slot_;
    push.ramp = ramp_slot_;
    push.source_width = source_width_;
    push.source_height = source_height_;
    push.scale_x = 1.0f;
    push.scale_y = 1.0f;
    push.hdr_flags = CodeFlags();
    push.gap = source_gap_;
    push.ui = LayersUi();
    push.ui_alpha = LayersAlpha();
    passes_->DrawInto(list, chain_[0], ramp_pipeline_.get(), &push, sizeof(push));
  }
  for (uint32_t i = 1; i <= passes; ++i) {
    pass_timing_->Mark(list, "fsr1 easu");
    const HostImage& in = chain_[i - 1];
    HostImage& out = chain_[i];
    EasuPush push{};
    push.source = in.slot;
    push.ratio_x = float(in.width) / float(out.width);
    push.ratio_y = float(in.height) / float(out.height);
    push.input_size_inv_x = 1.0f / float(in.width);
    push.input_size_inv_y = 1.0f / float(in.height);
    passes_->DrawInto(list, out, easu_pipeline_.get(), &push, sizeof(push));
  }
  if (stretch) {
    pass_timing_->Mark(list, "fsr1 rcas");
    const HostImage& in = chain_[passes];
    RcasPush push{};
    push.source = in.slot;
    push.sharpness = sharpness_;
    push.input_max_x = int32_t(in.width) - 1;
    push.input_max_y = int32_t(in.height) - 1;
    passes_->DrawInto(list, chain_[passes + 1], rcas_offscreen_pipeline_.get(), &push,
                      sizeof(push));
    final_ = passes + 1;
    route_ = Route::kFsrStretch;
    ++stats_.fsr_stretched;
  } else {
    final_ = passes;
    route_ = Route::kFsr;
  }
  ++stats_.fsr;
}

bool PresentPass::FsrPipelinesReady() {
  fsr_wanted_ = true;  // BuildOutput makes the RCAS of a set built from now on
  if (fsr_build_.Collect()) {
    AdoptFsrPipelines();
  }
  const bool need_shared = !ramp_pipeline_ || !easu_pipeline_ || !rcas_offscreen_pipeline_;
  const bool need_rcas = !rcas_pipeline_;
  if (!need_shared && !need_rcas) {
    return true;
  }
  const Output& out = outputs_[hdr_ ? 1 : 0];
  // Busy, not Running: a job that ended since Collect looked is collected next time, and what it
  // made (or that it failed) must not be cleared by the staging below before then.
  if (fsr_failed_ || fsr_build_.Busy() || !out.built) {
    return false;
  }
  // What the worker reads is taken here, on the render thread: the set in use's RCAS shader and
  // format (a built set is never made again, BuildOutput) and the shaders Initialize made.
  const plume::RenderShader* rcas_shader = hdr_ ? out.rcas_hdr_shader.get() : rcas_shader_.get();
  const plume::RenderFormat format = out.format;
  fsr_made_ = FsrMade{};
  fsr_made_.shared = need_shared;
  fsr_made_.rcas_hdr = hdr_;
  REXLOG_INFO("[gpu] present: FSR1 was off at start: its {} pipeline(s) are made on a worker "
              "thread, the bilinear present is used until they are",
              (need_shared ? 3 : 0) + (need_rcas ? 1 : 0));
  fsr_build_.Start([this, need_shared, need_rcas, rcas_shader, format] {
    const auto began = std::chrono::steady_clock::now();
    FsrMade& made = fsr_made_;
    bool ok = true;
    if (need_shared) {
      made.ramp = passes_->CreatePipeline(*shader_, kIntermediateFormat, "fsr1 gamma table");
      made.easu = passes_->CreatePipeline(*easu_shader_, kIntermediateFormat, "fsr1 easu");
      made.rcas_offscreen =
          passes_->CreatePipeline(*rcas_shader_, kIntermediateFormat, "fsr1 rcas (intermediate)");
      ok = made.ramp && made.easu && made.rcas_offscreen;
    }
    if (need_rcas) {
      made.rcas = passes_->CreatePipeline(*rcas_shader, format, "fsr1 rcas");
      ok = ok && made.rcas;
    }
    made.failed = !ok;
    made.ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now() - began)
                           .count());
  });
  return false;
}

void PresentPass::AdoptFsrPipelines() {
  FsrMade& made = fsr_made_;
  if (made.ramp) ramp_pipeline_ = std::move(made.ramp);
  if (made.easu) easu_pipeline_ = std::move(made.easu);
  if (made.rcas_offscreen) rcas_offscreen_pipeline_ = std::move(made.rcas_offscreen);
  if (made.rcas) outputs_[made.rcas_hdr ? 1 : 0].rcas_pipeline = std::move(made.rcas);
  UseOutput(hdr_);  // the set in use points at its RCAS
  if (made.failed) {
    fsr_failed_ = true;
    REXLOG_ERROR("[gpu] present: FSR1's pipelines could not be made in the background (Device "
                 "logged why); the bilinear present stays this session");
  } else {
    REXLOG_INFO("[gpu] present: the background build made FSR1's pipelines in {:.1f} ms",
                double(made.ns) / 1.0e6);
  }
  made = FsrMade{};
}

bool PresentPass::EnsureIntermediate(uint32_t index, uint32_t width, uint32_t height) {
  return passes_->EnsureOutputImage(output_fallback::Kind::kTarget, chain_[index], width, height, kIntermediateFormat,
                              "fsr1 intermediate");
}

std::string PresentPass::TakeSummary() {
  std::string text = std::format(
      "present: {} guest presents, {} drawn, front buffer from memory {} (not a resolve "
      "product), gamma table written {}, FSR1 {} ({} stretched, {} failed, {} before its "
      "pipelines were made), scaled with the table first {} ({} failed)",
      stats_.guest_presents, stats_.drawn, stats_.from_memory, stats_.ramp_writes, stats_.fsr,
      stats_.fsr_stretched, stats_.fsr_failed, stats_.fsr_pending, stats_.ramped,
      stats_.ramped_failed);
  stats_ = Stats{};
  return text;
}

}  // namespace mcla::gpu

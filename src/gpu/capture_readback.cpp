// MCLA GPU renderer -- capture mode: the take's readback. See capture_readback.h.
//
// The recording is FlickerProbe::Record's (flicker_probe.cpp): the present pass drawn 1:1 into a target of its own, the
// target copied into a readback buffer through Plume.

#include "capture_readback.h"
#include "capture_final_rules.h"
#include "mc_engine/cinematic/capture_overlay.h"

#include <algorithm>
#include <cstring>
#include <thread>

#include <rex/logging/log_category.h>

#include "device.h"
#include "frame_layers.h"
#include "gbuffer.h"
#include "host_passes.h"
#include "mc_engine/cinematic/capture_core.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "settings/larecomp_settings.h"
#include "pass_timing.h"
#include "present.h"
#include "swap_chain.h"

namespace mcla::gpu {

namespace {
static_assert(SwapChain::FormatFor(false) == plume::RenderFormat::B8G8R8A8_UNORM ||
              SwapChain::FormatFor(false) == plume::RenderFormat::R8G8B8A8_UNORM);

double MillisSince(std::chrono::steady_clock::time_point from) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
}

void CopyPlane(plume::RenderCommandList& list, const VisualSource& image,
               plume::RenderBuffer& readback, const vis::Plane& plane, uint64_t base) {
  const auto& crop = plane.crop;
  const plume::RenderBox box(crop.x, crop.y, crop.x + crop.width, crop.y + crop.height);
  if (image.layout != plume::RenderTextureLayout::COPY_SOURCE) {
    list.barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::COPY_SOURCE));
  }
  list.copyTextureRegion(
      plume::RenderTextureCopyLocation::PlacedFootprint(&readback, image.format, crop.width,
                                                        crop.height, 1, plane.row_pitch / plane.pixel_bytes,
                                                        base + plane.offset),
      plume::RenderTextureCopyLocation::Subresource(image.texture), 0, 0, 0, &box);
  if (image.layout != plume::RenderTextureLayout::COPY_SOURCE) {
    list.barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                  plume::RenderTextureBarrier(image.texture, image.layout));
  }
}
}  // namespace

VisualSource VisualSource::Image(const HostImage* image, uint32_t channel_offset) {
  if (!image || !image->texture || image->samples != 1) return {};
  return {image->texture.get(), image->format, image->layout, image->width, image->height, channel_offset};
}

bool SnapshotVisualSource(plume::RenderCommandList* list, HostPasses& passes,
                          const VisualSource& source, HostImage& snapshot) {
  if (!list || !source.texture || !source.width || !source.height ||
      source.layout == plume::RenderTextureLayout::UNKNOWN ||
      !passes.EnsureImage(snapshot, source.width, source.height, source.format, "visual capture snapshot")) return false;
  const plume::RenderTextureBarrier before[] = {
      plume::RenderTextureBarrier(source.texture, plume::RenderTextureLayout::COPY_SOURCE),
      plume::RenderTextureBarrier(snapshot.texture.get(), plume::RenderTextureLayout::COPY_DEST)};
  list->barriers(plume::RenderBarrierStage::COPY, before, 2);
  list->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(snapshot.texture.get()),
                          plume::RenderTextureCopyLocation::Subresource(source.texture));
  const plume::RenderTextureBarrier after[] = {
      plume::RenderTextureBarrier(source.texture, source.layout),
      plume::RenderTextureBarrier(snapshot.texture.get(), plume::RenderTextureLayout::SHADER_READ)};
  list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE, after, 2);
  snapshot.layout = plume::RenderTextureLayout::SHADER_READ;
  return true;
}

void CaptureReadback::Initialize(Device& device, FrameRing& frames, PassTiming& pass_timing) {
  device_ = &device;
  frames_ = &frames;
  pass_timing_ = &pass_timing;
  shut_down_ = false;
}

void CaptureReadback::Shutdown() {
  shut_down_ = true;
  overlay_pending_ = false;
  overlay_source_ = nullptr;
  framebuffer_.reset();
  target_.reset();
  for (Readback& r : readbacks_) {
    r.buffer.reset();
    r.busy = false;
  }
  device_ = nullptr;
  frames_ = nullptr;
  pass_timing_ = nullptr;
}

void CaptureReadback::ReleaseTarget() {
  // The old objects die after the frames that use them, and the copies still in flight are dropped when they land (generation).
  ++generation_;
  if (framebuffer_) {
    frames_->Retire(std::move(framebuffer_));
  }
  if (target_) {
    frames_->Retire(std::move(target_));
  }
  for (Readback& r : readbacks_) {
    if (r.buffer) {
      frames_->Retire(std::move(r.buffer));
    }
    r.busy = false;
  }
  active_readbacks_ = 0;
  next_readback_ = 0;
  width_ = 0;
  height_ = 0;
  visual_width_ = 0;
  visual_height_ = 0;
  overlay_logged_source_ = -1;
}

bool CaptureReadback::EnsureTarget(uint32_t width, uint32_t height, uint32_t visual_width,
                                   uint32_t visual_height, uint32_t buffers, bool legacy,
                                   uint64_t visual_capacity, bool final,
                                   plume::RenderFormat final_format) {
  buffers = std::clamp<uint32_t>(buffers, 2, kReadbacks);
  if (width == width_ && height == height_ && buffers == active_readbacks_ &&
      visual_width == visual_width_ && visual_height == visual_height_ &&
      legacy == legacy_ && visual_capacity == visual_capacity_ && final == bool(target_)) {
    return true;
  }
  // A new size, or another number of buffers: the old objects go.
  ReleaseTarget();
  width_ = width;
  height_ = height;
  visual_width_ = visual_width;
  visual_height_ = visual_height;
  row_pitch_ = (width * 4 + 255) / 256 * 256;
  legacy_ = legacy;
  visual_capacity_ = visual_capacity;
  const uint64_t legacy_bytes = legacy ? uint64_t(row_pitch_) * height : 0;
  visual_base_ = vis::Align(legacy_bytes, 512);

  if (final) {
    const auto desc = plume::RenderTextureDesc::Texture2D(
        visual_width, visual_height, 1, final_format, plume::RenderTextureFlag::RENDER_TARGET);
    target_ = device_->CreateTexture(desc, "capture target");
    if (target_) {
      const plume::RenderTexture* attachments[1] = {target_.get()};
      framebuffer_ = device_->CreateFramebuffer(plume::RenderFramebufferDesc(attachments, 1),
                                                "capture framebuffer");
    }
  }
  const uint64_t bytes = visual_capacity ? visual_base_ + visual_capacity : legacy_bytes;
  bool ok = !final || (target_ && framebuffer_);
  for (uint32_t i = 0; i < buffers && ok; ++i) {
    readbacks_[i].buffer = device_->CreateBuffer(
        plume::RenderBufferDesc::ReadbackBuffer(bytes), "capture readback");
    ok = readbacks_[i].buffer != nullptr;
  }
  if (!ok) {
    REXLOG_ERROR("[cap] the {}x{} target or its readbacks could not be made", width, height);
    framebuffer_.reset();
    target_.reset();
    for (Readback& r : readbacks_) {
      r.buffer.reset();
    }
    width_ = height_ = 0;
    visual_width_ = visual_height_ = 0;
    active_readbacks_ = 0;
    return false;
  }
  active_readbacks_ = buffers;
  REXLOG_INFO("[cap] readback: {}x{}, {} GPU readback buffers of {:.1f} MiB", width, height,
              buffers, double(bytes) / 1048576.0);
  return true;
}

void CaptureReadback::BeginPresent(uint64_t tag) {
  tag_ = (tag & mc::cinematic::capture::kTagCapture) != 0 ? tag : 0;
  handled_ = false;
  // The take is over (its last frame was read back before the gate let it end): nothing stays allocated between takes.
  if (active_readbacks_ && tag_ == 0 && !mc::cinematic::CaptureTakeActive() && frames_) {
    ReleaseTarget();
  }
}

void CaptureReadback::EndPresent() {
  overlay_pending_ = false;
  overlay_source_ = nullptr;
  if (tag_ != 0 && !handled_) {
    Lost("the present did not record the readback (device lost, minimised, frame generation on, or an early return)");
  }
  if (tag_ != 0) visual_sources_ = {};
  tag_ = 0;
  handled_ = false;
}

void CaptureReadback::Lost(const char* why) {
  if (tag_ == 0 || handled_) {
    return;
  }
  handled_ = true;
  mc::cinematic::CaptureFrameLost(tag_ & mc::cinematic::capture::kTagUpdateMask, why);
}

void CaptureReadback::Record(plume::RenderCommandList* list, PresentPass& present, GBuffer& gbuffer,
                             const FrameLayers& layers, plume::RenderTexture* swapchain_image,
                             plume::RenderTexture* sdr_transport_image,
                             plume::RenderFormat swapchain_format, uint32_t overlay_width,
                             uint32_t overlay_height, bool swapchain_transfer) {
  if (tag_ == 0 || handled_ || !list || !device_ || !frames_ || !pass_timing_ || shut_down_) {
    return;
  }
  const uint64_t update = tag_ & mc::cinematic::capture::kTagUpdateMask;
  const auto config = mc::cinematic::CaptureVisualConfig();
  const auto final_plan = capture_final::MakePlan(
      present.hdr_output(), config.legacy, bool(config.mask & vis::Bit(vis::kFinal)),
      SwapChain::FormatFor(false), plume::RenderFormat::B8G8R8A8_UNORM);
  const auto overlay_plan = capture_final::MakeOverlaySourcePlan(
      present.hdr_output(), sdr_transport_image != nullptr, config.legacy, swapchain_transfer,
      SwapChain::FormatFor(false), swapchain_format, plume::RenderFormat::B8G8R8A8_UNORM);
  if (final_plan.reject_legacy || overlay_plan.reject_legacy) {
    Lost("the output is HDR10; the readback is of the 8-bit SDR picture (turn mcla_gpu_hdr off)");
    return;
  }
  const bool overlay_requested =
      mc::cinematic::capture::overlay::IncludesOverlay(
          mc::cinematic::capture::overlay::SelectPoint(
              larecomp::settings::mcla_capture_overlay.Get()));
  if (overlay_requested && overlay_plan.reject_no_transfer_source) {
    Lost("the swap chain surface does not support copy-source images; the overlay capture is refused "
         "(turn mcla_capture_overlay off or use an SDR transport output)");
    return;
  }
  if (!present.source_ready()) {
    Lost("no front buffer to read back");
    return;
  }
  plume::RenderTexture* overlay_candidate = nullptr;
  switch (overlay_plan.source) {
    case capture_final::OverlaySourceKind::kSwapChain: overlay_candidate = swapchain_image; break;
    case capture_final::OverlaySourceKind::kSdrTransportImage: overlay_candidate = sdr_transport_image; break;
    default: break;
  }
  const bool overlay_capture = mc::cinematic::capture::overlay::Eligible(
      larecomp::settings::mcla_capture_overlay.Get(), config.legacy,
      overlay_candidate != nullptr, overlay_width, overlay_height);
  plume::RenderTexture* const overlay_source = overlay_capture ? overlay_candidate : nullptr;
  const auto t0 = std::chrono::steady_clock::now();
  const uint32_t visual_width = present.source_width();
  const uint32_t visual_height = present.source_height();
  const uint32_t width = overlay_capture ? overlay_width : visual_width;
  const uint32_t height = overlay_capture ? overlay_height : visual_height;
  const bool sample = config.Samples(update);
  const bool final = final_plan.final;
  if (config.crop.width && !config.crop.Fits(visual_width, visual_height)) {
    Lost("the visual capture rectangle is outside the guest visual frame");
    mc::cinematic::CaptureVisualFail("visual capture rectangle outside the guest visual frame");
    return;
  }
  if (config.mask && config.first != visual_take_) {
    visual_take_ = config.first;
    missing_streams_ = 0;
    logged_streams_ = 0;
    ReleaseTarget();
  }
  uint64_t capacity = visual_capacity_;
  uint64_t scratch = 0;
  if (config.mask && !active_readbacks_) {
    uint32_t max_width = visual_width, max_height = visual_height;
    for (const auto& source : visual_sources_.images) {
      max_width = std::max(max_width, source.width);
      max_height = std::max(max_height, source.height);
    }
    max_width = std::max(max_width, visual_sources_.tone_output.width);
    max_height = std::max(max_height, visual_sources_.tone_output.height);
    if (config.mask & (vis::Bit(vis::kClass) | vis::Bit(vis::kReflHit))) {
      max_width = std::max(max_width, gbuffer.frame().width);
      max_height = std::max(max_height, gbuffer.frame().height);
    }
    if (config.mask & vis::Bit(vis::kClass)) {
      scratch += uint64_t(max_width) * max_height;
    }
    if ((config.mask & vis::Bit(vis::kReflHit)) && visual_sources_.native_reflection_fallback) {
      scratch += uint64_t(max_width) * max_height * vis::kStreams[vis::kReflHit].max_source_bytes;
    }
    // A requested input can first appear after the take starts. Reserve its
    // snapshot even when this first frame has no source for it yet.
    for (uint32_t i = vis::kShadowMask; i < vis::kCount; ++i) {
      if (config.mask & (1u << i))
        scratch += uint64_t(max_width) * max_height * vis::kStreams[i].max_source_bytes;
    }
    if (config.mask & vis::Bit(vis::kToneCurve)) scratch += uint64_t(max_width) * max_height * 8;
    if (final && !config.legacy) scratch += uint64_t(visual_width) * visual_height * 4;
    const auto& road = visual_sources_.images[vis::kRoadRefl];
    capacity = 0;
    for (uint32_t i = 0; i < vis::kCount; ++i) {
      if (config.mask & (1u << i)) {
        const uint32_t stream_width = i == vis::kRoadRefl ? std::max(road.width, (max_width + 1) / 2) : max_width;
        const uint32_t stream_height = i == vis::kRoadRefl ? std::max(road.height, (max_height + 1) / 2) : max_height;
        vis::Place(vis::StreamCrop(i, config.crop, visual_width, visual_height, stream_width, stream_height),
                   stream_width, stream_height, vis::kStreams[i].max_source_bytes, 0, false, capacity);
        if (i == vis::kToneCurve) {
          vis::Place(vis::StreamCrop(i, config.crop, visual_width, visual_height, stream_width, stream_height),
                     stream_width, stream_height, 8, 0, false, capacity);
        }
        if (vis::kAtmosphereMask & (1u << i)) {
          scratch += uint64_t(stream_width) * stream_height * vis::kStreams[i].max_source_bytes;
        }
      }
    }
  } else if (!config.mask) {
    capacity = 0;
  }
  const uint64_t legacy_bytes = config.legacy ? vis::Align(uint64_t(width) * 4, 256) * height : 0;
  const uint64_t extra = capacity ? capacity + vis::Align(legacy_bytes, 512) - legacy_bytes : 0;
  // The take's memory plan first: how many readback buffers fit the cap and the free memory (2 is enough in lock-step; a lag needs them all).
  const uint32_t gpu_min = mc::cinematic::CaptureLag() == 0 ? 2 : kReadbacks;
  const mc::cinematic::MemoryGrant grant =
      mc::cinematic::CaptureMemoryPlan(width, height, kReadbacks, gpu_min, config.legacy, extra, scratch);
  if (!grant.ok) {
    Lost("the take's memory plan does not fit, or the picture size changed (the [cap] TAKE FAILED line says which)");
    return;
  }
  if (!EnsureTarget(width, height, visual_width, visual_height, grant.gpu_buffers, config.legacy,
                    capacity, final, final_plan.format)) {
    Lost("the readback target could not be made");
    return;
  }
  mc::cinematic::FrameFormat format;
  format.width = width_;
  format.height = height_;
  format.bgra = final_plan.bgra;
  if (!mc::cinematic::CaptureSinkOpen(format)) {
    Lost("the take's sink is not open (the take ended, or the size changed)");
    return;
  }
  Readback& r = readbacks_[next_readback_];
  if (r.busy || !r.buffer) {
    Lost("every GPU readback buffer is still in flight");
    return;
  }
  const uint32_t index = next_readback_;
  next_readback_ = (next_readback_ + 1) % active_readbacks_;

  pass_timing_->Mark(list, "capture");
  if (target_ && framebuffer_ &&
      ((config.legacy && !overlay_capture) || (sample && (config.mask & vis::Bit(vis::kFinal))))) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(target_.get(), plume::RenderTextureLayout::COLOR_WRITE));
    list->setFramebuffer(framebuffer_.get());
    present.DrawUnscaled(list);
    list->setFramebuffer(nullptr);
    list->barriers(plume::RenderBarrierStage::COPY,
                   plume::RenderTextureBarrier(target_.get(), plume::RenderTextureLayout::COPY_SOURCE));
    if (config.legacy && !overlay_capture) {
      list->copyTextureRegion(
          plume::RenderTextureCopyLocation::PlacedFootprint(r.buffer.get(), final_plan.format, width_, height_,
                                                            1, row_pitch_ / 4, 0),
          plume::RenderTextureCopyLocation::Subresource(target_.get()));
    }
    visual_sources_.images[vis::kFinal] = {target_.get(), final_plan.format, plume::RenderTextureLayout::COPY_SOURCE,
                                         visual_width, visual_height, 0, format.bgra};
  }
  vis::Frame visual_frame;
  uint64_t visual_used = 0;
  if (sample) {
    visual_frame.index = update - config.first;
    visual_frame.empty = config.mask & visual_sources_.empty;
    if (config.mask & vis::Bit(vis::kClass)) {
      const auto layer = layers.presentable();
      TextureKey front;
      const bool ui = present.front_key(&front) && layer.IsPictureOf(front) && layers.UiAlphaFor(layer) > 0.0f;
      visual_sources_.images[vis::kClass] = VisualSource::Image(
          gbuffer.DrawCaptureClass(list, visual_sources_.depth, ui ? layer.ui : nullptr, layer.gap));
    }
    if ((config.mask & vis::Bit(vis::kReflHit)) && visual_sources_.native_reflection_fallback) {
      auto& hit = visual_sources_.images[vis::kReflHit];
      hit = VisualSource::Image(gbuffer.DrawCaptureReflectionFallback(list, visual_sources_.depth, visual_sources_.road_view_drawn));
      hit.alternate = true;
    }
    for (uint32_t i = 0; i < vis::kCount; ++i) {
      const uint32_t bit = 1u << i;
      if (!(config.mask & bit) || (visual_frame.empty & bit)) continue;
      if (i == vis::kToneCurve && !larecomp::settings::mcla_capture_tone_curve.Get()) {
        visual_frame.absent[i] = vis::Absence::kOff;
        continue;
      }
      const auto& src = visual_sources_.images[i];
      const auto& tone_output = visual_sources_.tone_output;
      const uint32_t pixel_bytes = plume::RenderFormatSize(src.format);
      if (!src.texture || !src.width || !src.height || !pixel_bytes || !vis::CaptureFormatMatches(i, src.format) ||
          src.layout == plume::RenderTextureLayout::UNKNOWN ||
          (i == vis::kToneCurve &&
           (src.format != plume::RenderFormat::R16G16B16A16_FLOAT || !tone_output.texture ||
            tone_output.format != src.format || tone_output.width != src.width || tone_output.height != src.height ||
            tone_output.layout == plume::RenderTextureLayout::UNKNOWN ||
            !vis::TonePairMatches(src.origin, tone_output.origin, config.first, update,
                                  src.draw_serial, tone_output.draw_serial, visual_sources_.tone_constants.draw_serial)))) {
        if (i >= vis::kShadowMask) visual_frame.absent[i] = visual_sources_.absent[i] == vis::Absence::kNone
                                                              ? vis::Absence::kUnavailable : visual_sources_.absent[i];
        if (!(missing_streams_ & bit)) {
          REXLOG_WARN("[cap] {} has no readable target for update {} (omitted)", vis::kStreams[i].name, update);
          missing_streams_ |= bit;
        }
        continue;
      }
      uint64_t next = visual_used;
      auto plane = vis::Place(vis::StreamCrop(i, config.crop, visual_width, visual_height, src.width, src.height),
                              src.width, src.height, pixel_bytes, src.channel_offset, src.swap_rb, next);
      plane.alternate = src.alternate;
      if (i >= vis::kShadowMask) {
        plane.produced_frame = i == vis::kMirror
            ? vis::MirrorProducedFrame(src.origin, config.first, update, src.age_frames)
            : vis::ProducedFrame(static_cast<vis::Buffer>(i), src.age_known, visual_frame.index, src.age_frames);
        if (i == vis::kMirror) plane.renderer_age = src.age_frames;
        plane.stage = src.stage;
        plane.depth_tag_mask = src.depth_tag_mask;
        plane.sampling = src.sampling;
        plane.depth_grid = src.depth_grid;
        plane.depth_phase = src.depth_phase;
        plane.render_width = src.render_width;
        plane.render_height = src.render_height;
        plane.frame_width = visual_width;
        plane.frame_height = visual_height;
      }
      vis::Plane tone_plane;
      if (i == vis::kToneCurve) {
        tone_plane = vis::Place(plane.crop, tone_output.width, tone_output.height, 8, 0, false, next);
        plane.produced_frame = tone_plane.produced_frame = int64_t(visual_frame.index);
        plane.draw_serial = src.draw_serial;
        tone_plane.draw_serial = tone_output.draw_serial;
      }
      if (next > visual_capacity_) {
        mc::cinematic::CaptureVisualFail("a visual target outgrew the take's readback reservation");
        break;
      }
      CopyPlane(*list, src, *r.buffer, plane, visual_base_);
      if (i == vis::kToneCurve) {
        CopyPlane(*list, tone_output, *r.buffer, tone_plane, visual_base_);
        visual_frame.tone_output = tone_plane;
        visual_frame.tone_constants = visual_sources_.tone_constants;
      }
      if (!(logged_streams_ & bit)) {
        logged_streams_ |= bit;
        REXLOG_INFO("[cap] {} source {}x{}, crop {},{} {}x{}{}",
                    vis::kStreams[i].name, plane.width, plane.height, plane.crop.x,
                    plane.crop.y, plane.crop.width, plane.crop.height,
                    plane.alternate ? " (alternate target)" : "");
      }
      visual_frame.planes[i] = plane;
      visual_used = next;
    }
  }
  // What follows is the present pass again.
  pass_timing_->Mark(list, "present");
  const double record_ms = MillisSince(t0);
  const uint64_t generation = generation_;
  const bool mirror_needs_coverage = sample && visual_sources_.mirror_needs_coverage;
  auto* mirror_coverage = mirror_needs_coverage ? visual_sources_.mirror_coverage : nullptr;
  const FrameWork coverage_work = mirror_coverage ? frames_->TrackWork() : FrameWork{};
  if (overlay_capture) {
    if (overlay_logged_source_ != static_cast<int>(overlay_plan.source)) {
      overlay_logged_source_ = static_cast<int>(overlay_plan.source);
      REXLOG_INFO("[cap] final overlay source: {} {}x{}, format {}",
                  overlay_plan.source == capture_final::OverlaySourceKind::kSwapChain
                      ? "swap chain image"
                      : "SDR transport image",
                  overlay_width, overlay_height, static_cast<int>(overlay_plan.format));
    }
    overlay_pending_ = true;
    overlay_source_ = overlay_source;
    overlay_format_ = overlay_plan.format;
    overlay_readback_ = index;
    overlay_update_ = update;
    overlay_generation_ = generation;
    overlay_record_ms_ = record_ms;
    overlay_visual_frame_ = visual_frame;
    overlay_visual_used_ = visual_used;
    overlay_mirror_needs_coverage_ = mirror_needs_coverage;
    overlay_mirror_coverage_ = mirror_coverage;
    overlay_coverage_work_ = coverage_work;
    return;
  }
  r.busy = true;
  handled_ = true;
  frames_->RetireAction([this, index, update, generation, record_ms, visual_frame, visual_used,
                         mirror_needs_coverage, mirror_coverage, coverage_work] {
    Process(index, update, generation, record_ms, visual_frame, visual_used, mirror_needs_coverage,
            mirror_coverage, coverage_work);
  });
  sync_pending_ = mc::cinematic::CaptureSyncReadback(update);
}

void CaptureReadback::RecordFinalOverlay(plume::RenderCommandList* list) {
  if (!overlay_pending_) return;
  overlay_pending_ = false;
  plume::RenderTexture* source = overlay_source_;
  overlay_source_ = nullptr;
  if (!list || !source || shut_down_ || !device_ || !frames_ || !pass_timing_ || tag_ == 0 || handled_) {
    if (!shut_down_ && tag_ != 0 && !handled_) Lost("the final overlay readback could not be recorded");
    return;
  }
  if (overlay_generation_ != generation_ || overlay_readback_ >= active_readbacks_) {
    Lost("the readback target was made again before the overlay copy");
    return;
  }
  Readback& r = readbacks_[overlay_readback_];
  if (r.busy || !r.buffer) {
    Lost("every GPU readback buffer is still in flight");
    return;
  }
  pass_timing_->Mark(list, "capture");
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderTextureBarrier(source, plume::RenderTextureLayout::COPY_SOURCE));
  list->copyTextureRegion(
      plume::RenderTextureCopyLocation::PlacedFootprint(r.buffer.get(), overlay_format_, width_, height_, 1,
                                                        row_pitch_ / 4, 0),
      plume::RenderTextureCopyLocation::Subresource(source));
  pass_timing_->Mark(list, "present");
  r.busy = true;
  handled_ = true;
  const FrameWork coverage_work = overlay_coverage_work_;
  frames_->RetireAction([this, index = overlay_readback_, update = overlay_update_,
                         generation = overlay_generation_, record_ms = overlay_record_ms_,
                         visual_frame = overlay_visual_frame_, visual_used = overlay_visual_used_,
                         mirror_needs_coverage = overlay_mirror_needs_coverage_,
                         mirror_coverage = overlay_mirror_coverage_, coverage_work] {
    Process(index, update, generation, record_ms, visual_frame, visual_used, mirror_needs_coverage,
            mirror_coverage, coverage_work);
  });
  sync_pending_ = mc::cinematic::CaptureSyncReadback(overlay_update_);
}

void CaptureReadback::AfterAdvance() {
  if (!sync_pending_ || !frames_) {
    return;
  }
  sync_pending_ = false;
  // The frame just submitted is "the previous frame" of the slot Advance moved to: waiting for it runs its retire actions,
  // so Process has run when this returns (the readback is in the ring).
  // CHECK: kFramesInFlight is 2, so "the other slot" is the one just submitted; WaitPreviousFrame was written for the FidelityFX
  // backend (frame_generation_ffx.cpp) and is called here with no list open, which its comment allows but nothing else does.
  wait_start_ = Clock::now();
  wait_valid_ = true;
  frames_->WaitPreviousFrame();
  wait_valid_ = false;
}

void CaptureReadback::Process(uint32_t readback, uint64_t update, uint64_t generation,
                              double record_ms, vis::Frame visual_frame, uint64_t visual_used,
                              bool mirror_needs_coverage, plume::RenderQueryPool* mirror_coverage,
                              const FrameWork& coverage_work) {
  if (shut_down_ || !device_) {
    return;  // the renderer is going away (the ring's last clean-up runs the action)
  }
  const auto t_in = Clock::now();
  if (generation != generation_) {
    mc::cinematic::CaptureFrameLost(update, "the readback target was made again before the copy ran");
    return;
  }
  Readback& r = readbacks_[readback];
  r.busy = false;
  if (device_->IsLost()) {
    mc::cinematic::CaptureFrameLost(update, "device lost before the readback completed");
    return;
  }
  if (mirror_needs_coverage) {
    vis::ReadMirrorOverlay(visual_frame, FrameWorkCompleted(coverage_work),
                           [&] { return device_->ReadQueryResults(mirror_coverage); });
  }
  const bool needs_map = legacy_ || visual_used != 0;
  const auto* mapped = needs_map && r.buffer ? static_cast<const uint8_t*>(r.buffer->map()) : nullptr;
  if (needs_map && !mapped) {
    mc::cinematic::CaptureFrameLost(update, "the GPU readback buffer could not be mapped");
    return;
  }
  double stall_ms = 0.0;
  const mc::cinematic::HostBuffer host = mc::cinematic::CaptureAcquire(&stall_ms);
  if (!host.data) {
    if (mapped && r.buffer) r.buffer->unmap();
    mc::cinematic::CaptureFrameLost(update, "no host buffer (the sink is not open)");
    return;
  }
  const size_t row_bytes = size_t(width_) * 4;
  if (legacy_ && mapped) {
    if (row_pitch_ == row_bytes) {
      std::memcpy(host.data, mapped, row_bytes * height_);
    } else {
      for (uint32_t y = 0; y < height_; ++y) {
        std::memcpy(host.data + size_t(y) * row_bytes, mapped + size_t(y) * row_pitch_, row_bytes);
      }
    }
  }
  if (visual_capacity_) {
    uint8_t* dst = host.data + (legacy_ ? row_bytes * height_ : 0);
    std::memcpy(dst, &visual_frame, sizeof(visual_frame));
    if (visual_used && mapped) {
      std::memcpy(dst + sizeof(visual_frame), mapped + visual_base_, visual_used);
    }
  }
  if (mapped && r.buffer) r.buffer->unmap();
  // An emulated slow capture: the frame takes this much longer to read back.
  if (const double delay = mc::cinematic::CaptureDelayMs(); delay > 0.0) {
    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(delay));
  }
  mc::cinematic::FrameCosts costs;
  costs.update = update;
  costs.record_ms = record_ms;
  costs.gpu_ms = wait_valid_ ? std::chrono::duration<double, std::milli>(t_in - wait_start_).count() : 0.0;
  costs.copy_ms = MillisSince(t_in) - stall_ms;
  costs.stall_ms = stall_ms;
  if (processed_++ % 15 == 0) {
    const auto vram = device_->QueryVideoMemory();
    last_vram_mb_ = double(vram.used) / 1048576.0;
  }
  costs.vram_mb = last_vram_mb_;
  mc::cinematic::CaptureFrameDone(host, costs);
}

}  // namespace mcla::gpu

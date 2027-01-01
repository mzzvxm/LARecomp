#include "fg_xess_frame_inputs.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <utility>

#include <rex/logging/log_category.h>

#include "device.h"
#include "frame.h"
#include "frame_layers.h"
#include "host_shaders.h"
#include "present.h"
#include "settings/larecomp_settings.h"
#include "temporal.h"

namespace mcla::gpu {

void XessFrameInputs::Record(plume::RenderCommandList* list, FrameRing& frames, HostPasses& passes,
                             FrameLayers& layers, PresentPass& present, const TemporalSystem& temporal,
                             XessExtent output, plume::RenderFormat format, bool hdr, const std::function<void()>& over_ui) {
  const auto previous = history_;
  current_ = {};
  history_ = {};  // Missing inputs break history even when the back buffer is usable.
  const auto& frame = temporal.frame();
  const auto kept = temporal.motion().kept();
  const XessExtent render{frame.render_size[0], frame.render_size[1]};
  if (!frame.anchor_ok) return Skip(SkipReason::kAnchor);
  if (frame.view != temporal::View::kPlay) return Skip(SkipReason::kView);
  if (!kept.valid || !kept.depth || !kept.motion || !kept.depth->texture || !kept.motion->texture) {
    return Skip(SkipReason::kMotionMissing);
  }
  if (!XessMotionMatches(frame.frame, kept.frame, render, {kept.depth->width, kept.depth->height},
                         {kept.motion->width, kept.motion->height})) {
    return Skip(frame.frame != kept.frame ? SkipReason::kMotionStale : SkipReason::kMotionSize);
  }

  const auto layer = layers.presentable();
  TextureKey front;
  if (!present.ramp_ready()) return Skip(SkipReason::kRamp);
  if (!layer.valid || layer.pause_view || !layer.hudless || !layer.ui) return Skip(SkipReason::kLayers);
  if (!present.source_ready() || !present.front_key(&front) || !layer.IsPictureOf(front) ||
      layer.width != present.source_width() || layer.height != present.source_height() ||
      layer.gap >= layer.width || layer.gap >= layer.height) return Skip(SkipReason::kPicture);
  const HostImage* float_scene = layers.FloatSceneOf(layer, layer.width, layer.height);
  const auto& source = float_scene ? *float_scene : *layer.hudless;
  if (!source.texture || source.slot == kInvalidBindlessSlot || !layer.ui->texture ||
      layer.ui->slot == kInvalidBindlessSlot) return Skip(SkipReason::kLayers);

  XessGeometry geometry{render, output};
  auto& [x, y, w, h] = geometry.region;
  present.LastFit(&x, &y, &w, &h);
  if (!w || !h) return Skip(SkipReason::kEmptyFit);
  const bool format_changed = ui_.format != format;
  if (!ui_pipeline_ || format_changed) {
    frames.Retire(std::move(ui_pipeline_));
    frames.Retire(std::move(ui_shader_));
    const auto blob = DlssFrameGenerationUiPixelShader(hdr);
    ui_shader_ = passes.CreateShader(blob.data, blob.size, blob.name);
    if (ui_shader_) ui_pipeline_ = passes.CreatePipeline(*ui_shader_, format, "XeSS FG UI");
  }
  if (!ui_pipeline_ || !passes.EnsureImage(hudless_, output.width, output.height, format, "XeSS FG scene") ||
      !passes.EnsureImage(ui_, output.width, output.height, format, "XeSS FG UI")) {
    return Skip(SkipReason::kAllocation);
  }
  if (!layers.DrawFrameGenerationImages(list, present, layer, float_scene, hudless_, ui_, *ui_pipeline_, hdr)) {
    return Skip(SkipReason::kPicture);
  }

  std::array<uint32_t, 4> layer_fit{};
  present.LastFit(&layer_fit[0], &layer_fit[1], &layer_fit[2], &layer_fit[3]);
  if (layer_fit != geometry.region) return Skip(SkipReason::kFitMismatch);
  // A counter or a notice is on the back buffer and in neither layer. Drawn over the game's UI, the generated frames hold it as the
  // rendered ones do.
  if (over_ui) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS, plume::RenderTextureBarrier(ui_.texture.get(), plume::RenderTextureLayout::COLOR_WRITE));
    list->setFramebuffer(ui_.framebuffer.get());
    over_ui();
    list->setFramebuffer(nullptr);
  }
  const plume::RenderTextureBarrier readable[] = {
      {hudless_.texture.get(), plume::RenderTextureLayout::SHADER_READ},
      {ui_.texture.get(), plume::RenderTextureLayout::SHADER_READ},
      {kept.depth->texture.get(), plume::RenderTextureLayout::SHADER_READ},
      {kept.motion->texture.get(), plume::RenderTextureLayout::SHADER_READ},
  };
  list->barriers(plume::RenderBarrierStage::COMPUTE, readable, 4);
  hudless_.layout = ui_.layout = plume::RenderTextureLayout::SHADER_READ;
  current_ = {geometry, kept.depth, kept.motion, &hudless_, &ui_, XessRowMajor(frame.camera.view),
              XessRowMajor(frame.camera.projection), {frame.jitter[0], frame.jitter[1]},
              previous.ResetFor(frame.frame, geometry, format_changed || frame.reset || kept.motion_is_zero)};
  history_ = {frame.frame, geometry};
  ++attempts_;
  ++prepared_;
  if (logged_ != geometry || format_changed) {
    REXLOG_INFO("[gpu] XeSS FG: frame inputs {}x{}, scene and UI {}x{}, fit {}x{} at {},{} ({})",
                render.width, render.height, output.width, output.height, w, h, x, y, hdr ? "HDR10" : "SDR");
    logged_ = geometry;
  }
}

void XessFrameInputs::Skip(SkipReason reason) {
  current_ = {};
  history_ = {};
  ++attempts_;
  ++skipped_[static_cast<size_t>(reason)];
}

void XessFrameInputs::DumpIfRequested(plume::RenderCommandList* list, Device& device, FrameRing& frames) {
  if (!larecomp::settings::debug_menu.Get() || !larecomp::settings::mcla_test_xess_dump_inputs.Get()) {
    dumped_ = false;
    return;
  }
  if (dumped_ || !current_.hudless) return;
  dumped_ = true;
  const auto folder = std::filesystem::u8path(larecomp::settings::mcla_director_root.Get());
  if (folder.empty()) {
    REXLOG_WARN("[gpu] XeSS FG: input dump needs a Director root");
    return;
  }
  const bool hdr = hudless_.format == plume::RenderFormat::R10G10B10A2_UNORM;
  const auto dump = [&](const HostImage& image, const char* role) {
    const uint32_t row_bytes = image.width * 4;
    const uint32_t pitch = (row_bytes + 255) & ~255u;
    const uint32_t height = image.height;
    std::shared_ptr<plume::RenderBuffer> readback = device.CreateBuffer(
        plume::RenderBufferDesc::ReadbackBuffer(uint64_t(pitch) * height), "XeSS FG input dump");
    if (!readback) {
      REXLOG_WARN("[gpu] XeSS FG: could not allocate the {} input dump", role);
      return;
    }
    list->barriers(plume::RenderBarrierStage::COPY,
                   plume::RenderTextureBarrier(image.texture.get(), plume::RenderTextureLayout::COPY_SOURCE));
    list->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(
        readback.get(), image.format, image.width, height, 1, pitch / 4, 0),
        plume::RenderTextureCopyLocation::Subresource(image.texture.get()));
    list->barriers(plume::RenderBarrierStage::COMPUTE,
                   plume::RenderTextureBarrier(image.texture.get(), plume::RenderTextureLayout::SHADER_READ));
    const auto name = std::format("xess-fg-{}x{}-{}.{}", image.width, height, role, hdr ? "rgb10a2" : "bgra8");
    frames.RetireAction([readback = std::move(readback), &device, file = folder / name,
                         name, row_bytes, pitch, height] {
      if (device.IsLost()) return;
      const auto* bytes = static_cast<const char*>(readback->map());
      if (!bytes) {
        REXLOG_WARN("[gpu] XeSS FG: could not map {}", name);
        return;
      }
      std::ofstream out(file, std::ios::binary);
      for (uint32_t y = 0; y < height && out; ++y) out.write(bytes + size_t(y) * pitch, row_bytes);
      readback->unmap();
      out.close();
      if (out) REXLOG_INFO("[gpu] XeSS FG: wrote {}", name);
      else REXLOG_WARN("[gpu] XeSS FG: could not write {}", name);
    });
  };
  dump(hudless_, "hudless");
  dump(ui_, "ui");
}

void XessFrameInputs::LogSummary() {
  if (!attempts_) return;
  constexpr std::array names{"anchor", "view", "motion-missing", "motion-stale", "motion-size", "layers", "ramp",
                             "picture", "empty-fit", "allocation", "fit-mismatch", "idle", "capture", "debug-view"};
  static_assert(names.size() == static_cast<size_t>(SkipReason::kCount));
  std::string counts;
  for (size_t i = 0; i < names.size(); ++i) {
    counts += std::format(" {}={}", names[i], skipped_[i]);
  }
  REXLOG_INFO("[gpu] XeSS FG: frame inputs prepared {}/{}, skips{}", prepared_, attempts_, counts);
  attempts_ = prepared_ = 0;
  skipped_ = {};
}

void XessFrameInputs::Release(HostPasses& passes, FrameRing& frames) {
  LogSummary();
  if (!hudless_.texture && !ui_.texture && !ui_pipeline_ && !ui_shader_) return;
  current_ = {};
  history_ = {};
  logged_ = {};
  passes.ReleaseImage(hudless_);
  passes.ReleaseImage(ui_);
  frames.Retire(std::move(ui_pipeline_));
  frames.Retire(std::move(ui_shader_));
}

}  // namespace mcla::gpu

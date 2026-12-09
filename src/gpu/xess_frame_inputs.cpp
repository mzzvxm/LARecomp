#include "xess_frame_inputs.h"

#include <utility>

#include <rex/logging/log_category.h>

#include "frame.h"
#include "frame_layers.h"
#include "host_shaders.h"
#include "present.h"
#include "temporal.h"

namespace mcla::gpu {

void XessFrameInputs::Record(plume::RenderCommandList* list, FrameRing& frames, HostPasses& passes,
                             FrameLayers& layers, PresentPass& present, const TemporalSystem& temporal,
                             XessExtent output, plume::RenderFormat format, bool hdr) {
  const auto previous = history_;
  Skip();  // Missing inputs break the history, even when the back buffer can still be presented.
  const auto& frame = temporal.frame();
  const auto kept = temporal.motion().kept();
  const XessExtent render{frame.render_size[0], frame.render_size[1]};
  if (!frame.anchor_ok || frame.view != temporal::View::kPlay || !kept.valid ||
      !kept.depth || !kept.motion || !kept.depth->texture || !kept.motion->texture ||
      !XessMotionMatches(frame.frame, kept.frame, render, {kept.depth->width, kept.depth->height},
                         {kept.motion->width, kept.motion->height})) return;

  const auto layer = layers.presentable();
  TextureKey front;
  if (!present.source_ready() || !present.ramp_ready() || !present.front_key(&front) ||
      !layer.IsPictureOf(front) || layer.pause_view || !layer.hudless || !layer.ui ||
      layer.width != present.source_width() || layer.height != present.source_height() ||
      layer.gap >= layer.width || layer.gap >= layer.height) return;
  const HostImage* float_scene = layers.FloatSceneOf(layer, layer.width, layer.height);
  const auto& source = float_scene ? *float_scene : *layer.hudless;
  if (!source.texture || source.slot == kInvalidBindlessSlot || !layer.ui->texture ||
      layer.ui->slot == kInvalidBindlessSlot) return;

  XessGeometry geometry{render, output};
  auto& [x, y, w, h] = geometry.region;
  present.LastFit(&x, &y, &w, &h);
  if (!w || !h) return;
  const bool format_changed = ui_.format != format;
  if (!ui_pipeline_ || format_changed) {
    frames.Retire(std::move(ui_pipeline_));
    frames.Retire(std::move(ui_shader_));
    const auto blob = DlssFrameGenerationUiPixelShader(hdr);
    ui_shader_ = passes.CreateShader(blob.data, blob.size, blob.name);
    if (ui_shader_) ui_pipeline_ = passes.CreatePipeline(*ui_shader_, format, "XeSS FG UI");
  }
  if (!ui_pipeline_ || !passes.EnsureImage(hudless_, output.width, output.height, format, "XeSS FG scene") ||
      !passes.EnsureImage(ui_, output.width, output.height, format, "XeSS FG UI") ||
      !layers.DrawFrameGenerationImages(list, present, layer, float_scene, hudless_, ui_, *ui_pipeline_, hdr)) return;

  std::array<uint32_t, 4> layer_fit{};
  present.LastFit(&layer_fit[0], &layer_fit[1], &layer_fit[2], &layer_fit[3]);
  if (layer_fit != geometry.region) return;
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
  if (logged_ != geometry || format_changed) {
    REXLOG_INFO("[gpu] XeSS FG: frame inputs {}x{}, scene and UI {}x{}, fit {}x{} at {},{} ({})",
                render.width, render.height, output.width, output.height, w, h, x, y, hdr ? "HDR10" : "SDR");
    logged_ = geometry;
  }
}

void XessFrameInputs::Release(HostPasses& passes, FrameRing& frames) {
  if (!hudless_.texture && !ui_.texture && !ui_pipeline_ && !ui_shader_) return;
  Skip();
  logged_ = {};
  passes.ReleaseImage(hudless_);
  passes.ReleaseImage(ui_);
  frames.Retire(std::move(ui_pipeline_));
  frames.Retire(std::move(ui_shader_));
}

}  // namespace mcla::gpu

#include "frame_layers.h"

namespace mcla::gpu {

bool FrameLayers::EnsureImages() {
  constexpr auto format = plume::RenderFormat::R8G8B8A8_UNORM;
  if (underlay_.texture && (underlay_.width != host_width_ || underlay_.height != host_height_)) {
    // The images are made again: the layers that named them go.
    presented_ = Frame{};
    captured_ = Frame{};
  }
  if (!passes_->EnsureImage(underlay_, host_width_, host_height_, format,
                            "frame layers underlay") ||
      !passes_->EnsureImage(ui_, host_width_, host_height_, format, "frame layers ui")) {
    edram_->RecordOutputFailure(output_fallback::Kind::kUi);
    // Both or neither: a frame needs the two.
    passes_->ReleaseImage(underlay_);
    passes_->ReleaseImage(ui_);
    return false;
  }
  return true;
}

}  // namespace mcla::gpu

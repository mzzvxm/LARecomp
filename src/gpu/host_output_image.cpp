#include "host_passes.h"

#include "edram.h"

namespace mcla::gpu {

bool HostPasses::EnsureOutputImage(output_fallback::Kind kind, HostImage& image, uint32_t width,
                                   uint32_t height, plume::RenderFormat format, const char* name,
                                   plume::RenderTextureFlags flags, uint32_t samples) {
  if (EnsureImage(image, width, height, format, name, flags, samples)) return true;
  RecordOutputFailure(kind);
  return false;
}

void HostPasses::RecordOutputFailure(output_fallback::Kind kind) {
  if (output_targets_) output_targets_->RecordOutputFailure(kind);
}

}  // namespace mcla::gpu

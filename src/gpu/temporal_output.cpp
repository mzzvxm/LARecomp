#include "temporal_output.h"

#include "device.h"
#include "host_passes.h"

namespace mcla::gpu {

bool EnsureTemporalOutput(HostPasses& passes, Device& device, HostImage& output,
                          uint32_t width, uint32_t height, plume::RenderTextureFlags flags) {
  if (passes.EnsureImage(output, width, height, plume::RenderFormat::R16G16B16A16_FLOAT,
                         "temporal upscaler output", flags)) return true;
  device.RecordLargeOutputFailure(width, height, output_fallback::Kind::kUpscaler);
  return false;
}

}  // namespace mcla::gpu

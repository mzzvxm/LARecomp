#pragma once

#include <cstdint>
#include <plume_render_interface.h>

namespace mcla::gpu {
class Device;
class HostPasses;
struct HostImage;

bool EnsureTemporalOutput(HostPasses& passes, Device& device, HostImage& output,
                          uint32_t width, uint32_t height, plume::RenderTextureFlags flags);
}  // namespace mcla::gpu

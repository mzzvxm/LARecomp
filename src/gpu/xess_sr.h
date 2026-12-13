#pragma once

#include <memory>

#include "upscale_sizes.h"

namespace plume {
struct RenderCommandList;
}

namespace mcla::gpu {

class TemporalBackend;
class Device;

template <typename Params, typename Inputs>
constexpr Params XeSSFrameParams(const Inputs& in, bool first) {
  Params params{};
  params.jitterOffsetX = in.jitter[0];
  params.jitterOffsetY = in.jitter[1];
  params.exposureScale = 1.0f;
  params.resetHistory = first || in.reset;
  params.inputWidth = in.render_size[0];
  params.inputHeight = in.render_size[1];
  return params;
}

template <typename Params, typename Inputs, typename NativeTexture>
constexpr Params XeSSExecuteParams(const Inputs& in, bool first, NativeTexture native) {
  auto params = XeSSFrameParams<Params>(in, first);
  params.pColorTexture = native(in.color.texture);
  params.pVelocityTexture = native(in.motion.texture);
  params.pDepthTexture = native(in.depth.texture);
  params.pOutputTexture = native(in.output.texture);
  return params;
}

template <typename Params, typename Inputs, typename ImageInfo>
constexpr Params XeSSVulkanExecuteParams(const Inputs& in, bool first, ImageInfo image) {
  auto params = XeSSFrameParams<Params>(in, first);
  params.colorTexture = image(in.color, false);
  params.velocityTexture = image(in.motion, false);
  params.depthTexture = image(in.depth, false);
  params.outputTexture = image(in.output, true);
  return params;
}

std::unique_ptr<TemporalBackend> MakeXeSSSrBackend();
void ProbeXeSSSrHeadless(Device& device);
std::optional<XeSSInputLimits> ReadXeSSInputLimits(UpscaleExtent output, UpscaleMode mode);
void ClearXeSSGraphicsBindings(plume::RenderCommandList* list);

}  // namespace mcla::gpu

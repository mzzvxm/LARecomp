#pragma once

#include <memory>

#include "upscale_sizes.h"

namespace plume {
struct RenderCommandList;
}

namespace mcla::gpu {

class TemporalBackend;

template <typename Params, typename Inputs, typename NativeTexture>
constexpr Params XeSSExecuteParams(const Inputs& in, bool first, NativeTexture native) {
  Params params{};
  params.pColorTexture = native(in.color.texture);
  params.pVelocityTexture = native(in.motion.texture);
  params.pDepthTexture = native(in.depth.texture);
  params.pOutputTexture = native(in.output.texture);
  params.jitterOffsetX = in.jitter[0];
  params.jitterOffsetY = in.jitter[1];
  params.exposureScale = 1.0f;
  params.resetHistory = first || in.reset;
  params.inputWidth = in.render_size[0];
  params.inputHeight = in.render_size[1];
  return params;
}

std::unique_ptr<TemporalBackend> MakeXeSSSrBackend();
std::optional<XeSSInputLimits> ReadXeSSInputLimits(UpscaleExtent output, UpscaleMode mode);
void ClearXeSSGraphicsBindings(plume::RenderCommandList* list);

}  // namespace mcla::gpu

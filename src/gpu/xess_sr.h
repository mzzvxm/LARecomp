#pragma once

#include <memory>

#include "upscale_sizes.h"

namespace mcla::gpu {

class TemporalBackend;

std::unique_ptr<TemporalBackend> MakeXeSSSrBackend();
std::optional<XeSSInputLimits> ReadXeSSInputLimits(UpscaleExtent output, UpscaleMode mode);

}  // namespace mcla::gpu

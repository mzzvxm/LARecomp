#pragma once

#include "frame_generation_ffx.h"

namespace mcla::gpu {
std::unique_ptr<FrameGenerationBackend> MakeMetalFrameGeneration();
std::unique_ptr<FrameGenerationBackend> MakeMetalFrameGenerationForTest(plume::RenderDevice* device);
}

#pragma once

#include "edram.h"
#include "frame_generation.h"

namespace mcla::gpu {

// A generated frame's allocation record belongs to the active renderer output.
inline FrameGeneration::GenerateArgs GeneratedPresentArgs(const EdramTargets& targets) {
  return FrameGeneration::GenerateArgs(targets.resolution_scale());
}

}  // namespace mcla::gpu

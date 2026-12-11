#pragma once

#include "backend_choice.h"
#include <plume_render_interface.h>

namespace mcla::gpu {
inline plume::RenderBarrierStages TextureUploadReadStages(Backend backend) {
  namespace Stage = plume::RenderBarrierStage;
  return backend == Backend::kD3D12 || backend == Backend::kMetal
             ? Stage::GRAPHICS | Stage::COMPUTE : Stage::GRAPHICS;
}
}  // namespace mcla::gpu

#pragma once

#include <plume_render_interface_types.h>

namespace mcla::gpu::contact_bend {

// The shared linear depth is also read by pixel passes after the compute pass.
template <typename CommandList>
void PrepareBarriers(CommandList* list, plume::RenderTexture* linear, plume::RenderTexture* depth,
                     plume::RenderTexture* mask) {
  using Layout = plume::RenderTextureLayout;
  const plume::RenderTextureBarrier barriers[] = {{linear, Layout::SHADER_READ},
                                                   {depth, Layout::GENERAL},
                                                   {mask, Layout::GENERAL}};
  list->barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE, barriers, 3);
}

}  // namespace mcla::gpu::contact_bend

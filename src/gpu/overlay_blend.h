#pragma once
// How our overlay is blended (overlay.cpp): over the back buffer, and over XeSS frame generation's UI layer (xess_frame_inputs.cpp),
// which starts with no coverage. No renderer types: tested by xess_frame_rules_test.cpp.

#include <plume_render_interface.h>

namespace mcla::gpu {

inline plume::RenderBlendDesc OverlayBlend() {
  plume::RenderBlendDesc blend;
  blend.blendEnabled = true;
  blend.srcBlend = plume::RenderBlend::SRC_ALPHA;
  blend.dstBlend = plume::RenderBlend::INV_SRC_ALPHA;
  blend.blendOp = plume::RenderBlendOperation::ADD;
  // Coverage builds up as coverage does (a card's text over its backing is not more than whole), so that a layer holds the
  // overlay premultiplied. On a back buffer, cleared to full alpha, the result is full either way.
  blend.srcBlendAlpha = plume::RenderBlend::ONE;
  blend.dstBlendAlpha = plume::RenderBlend::INV_SRC_ALPHA;
  blend.blendOpAlpha = plume::RenderBlendOperation::ADD;
  return blend;
}

}  // namespace mcla::gpu

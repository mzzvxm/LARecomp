// The framebuffers that put a mask's coverage image beside the game's depth
// (upscaler_masks.h). They are EDRAM's, as the G-buffer's are: a depth target's
// texture is remade, grown, or released after a minute without use, and EDRAM
// retires every framebuffer that names it before the texture. One kept here
// outlived the texture, and on Vulkan its destructor then read freed memory.
#include "upscaler_masks.h"

namespace mcla::gpu {

plume::RenderFramebuffer* UpscalerMasks::DepthFramebuffer(Layer layer, EdramTargets& edram,
                                                          EdramTargets::Target& depth) {
  LayerState& l = layers_[size_t(layer)];
  if (!l.coverage.texture || !depth.texture) {
    return nullptr;
  }
  edram_ = &edram;
  plume::RenderFramebuffer* framebuffer = edram.Framebuffer(
      nullptr, 0, &depth, l.coverage.texture.get(), uint32_t(l.coverage.serial));
  if (!framebuffer) {
    ++stats_.image_failures;
  }
  return framebuffer;
}

void UpscalerMasks::DropFramebuffers(const plume::RenderTexture* coverage) {
  if (edram_ && coverage) {
    edram_->RetireFramebuffersWithExtra(coverage);
  }
}

}  // namespace mcla::gpu

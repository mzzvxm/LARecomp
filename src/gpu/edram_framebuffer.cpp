#include "edram.h"

#include "cache_insert.h"
#include "device.h"
#include "gpu.h"

namespace mcla::gpu {

void EdramTargets::RecordOutputFailure(output_fallback::Kind kind) const {
  if (device_) device_->RecordLargeOutputFailure(resolution_scale_.Edge(kAssumedScreenWidth),
                                                resolution_scale_.Edge(kAssumedScreenHeight), kind);
}

plume::RenderFramebuffer* EdramTargets::Framebuffer(Target* const* colors, uint32_t color_count, Target* depth,
                                                    const plume::RenderTexture* const* extras, uint32_t extra_count,
                                                    uint32_t extras_generation) {
  // The pipeline key has four colour slots: the EDRAM colours and the extra images share them.
  const uint32_t colors_used = std::min(color_count, kMaxExtraColors);
  const uint32_t extras_used =
      extras ? std::min(std::min(extra_count, kMaxExtraColors - colors_used), 3u) : 0u;
  FramebufferKey key;
  key.color_count = color_count;
  key.extra_count = extras_used;
  key.extra_generation = extras_used ? extras_generation : 0;
  for (uint32_t i = 0; i < extras_used; ++i) key.extras[i] = extras[i];
  for (uint32_t i = 0; i < colors_used; ++i) {
    key.targets[i] = colors[i];
    key.generations[i] = colors[i] ? colors[i]->generation : 0;
  }
  key.targets[4] = depth;
  key.generations[4] = depth ? depth->generation : 0;
  auto it = framebuffers_.find(key);
  if (it != framebuffers_.end()) return it->second.get();
  const plume::RenderTexture* attachments[kMaxExtraColors + 1] = {};
  uint32_t attachment_count = 0;
  for (uint32_t i = 0; i < colors_used; ++i) attachments[attachment_count++] = colors[i]->texture.get();
  for (uint32_t i = 0; i < extras_used; ++i) attachments[attachment_count++] = extras[i];
  plume::RenderFramebufferDesc desc(attachments, attachment_count,
                                    depth ? depth->texture.get() : nullptr);
  std::unique_ptr<plume::RenderFramebuffer> framebuffer =
      device_->CreateFramebuffer(desc, "edram framebuffer");
  if (!framebuffer) {
    RecordOutputFailure(output_fallback::Kind::kFramebuffer);
    return nullptr;
  }
  ++stats_.framebuffers_created;
  // Return the cached object even if the key was already inserted.
  return cache_insert::Held(framebuffers_, key, std::move(framebuffer));
}

}  // namespace mcla::gpu

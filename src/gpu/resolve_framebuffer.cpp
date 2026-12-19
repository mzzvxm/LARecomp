#include "resolve.h"

#include "device.h"
#include "format.h"

#include <algorithm>
#include <format>

namespace mcla::gpu {

bool ResolveCache::AllocateProductImages(Product& product, const plume::RenderTextureDesc& desc,
                                         std::string* why) {
  const auto& key = product.key;
  const auto format = product.format;
  const auto scale = product.scale;
  const std::string name = std::format("resolve product {}", key.Describe());
  product.texture = device_->CreateTexture(desc, name.c_str());
  if (!product.texture) {
    edram_->RecordOutputFailure(output_fallback::Kind::kResolve);
    *why = std::format("{} {}x{} with {} levels", format::PlumeFormatName(format),
                       scale.Edge(key.width), scale.Edge(key.height), key.levels());
    return false;
  }
  product.level_views.resize(key.levels());
  product.level_framebuffers.resize(key.levels());
  product.coverage.resize(key.levels());
  for (uint32_t level = 0; level < key.levels(); ++level) {
    Product::Coverage& c = product.coverage[level];
    c.cells_x = (std::max(uint32_t(key.width) >> level, 1u) + 7) / 8;
    c.cells_y = (std::max(uint32_t(key.height) >> level, 1u) + 7) / 8;
    c.bits.assign((size_t(c.cells_x) * c.cells_y + 63) / 64, 0);
  }
  if (edram_->aliasing()) {
    // Reach: the same cells, for what inherited resolves wrote.
    product.inherited = product.coverage;
  }
  for (uint32_t level = 0; level < key.levels(); ++level) {
    plume::RenderTextureViewDesc view = plume::RenderTextureViewDesc::Texture2D(format);
    view.mipSlice = level;
    view.mipLevels = 1;
    product.level_views[level] = device_->CreateTextureView(*product.texture, view, "resolve product level view");
    if (!product.level_views[level]) {
      edram_->RecordOutputFailure(output_fallback::Kind::kResolve);
      *why = std::format("render target view of level {}", level);
      return false;
    }
  }
  return true;
}

plume::RenderFramebuffer* ResolveCache::LevelFramebuffer(Product& p, uint32_t level) {
  if (level >= p.level_framebuffers.size()) {
    return nullptr;
  }
  if (!p.level_framebuffers[level]) {
    const plume::RenderTexture* textures[1] = {p.texture.get()};
    const plume::RenderTextureView* views[1] = {p.level_views[level].get()};
    plume::RenderFramebufferDesc desc(textures, 1);
    desc.colorAttachmentViews = views;
    p.level_framebuffers[level] = device_->CreateFramebuffer(desc, "resolve product level");
    if (!p.level_framebuffers[level]) edram_->RecordOutputFailure(output_fallback::Kind::kResolve);
  }
  return p.level_framebuffers[level].get();
}

}  // namespace mcla::gpu

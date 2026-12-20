#include "device.h"
#include "edram.h"
#include "format.h"
#include "output_test_directory.h"
#include "output_guard.h"
#include "output_warp_fixture.h"
#include "resolve.h"
#include "vulkan_pipeline_cache.h"

#include <rex/logging/logger.h>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace mcla::gpu {

Device::Device() = default;
Device::~Device() = default;
EdramTargets::~EdramTargets() = default;
ResolveCache::~ResolveCache() = default;
std::string TextureKey::Describe() const { return "test"; }
namespace format { const char* PlumeFormatName(plume::RenderFormat) { return "test"; } }
struct TestTexture final : plume::RenderTexture {
  std::unique_ptr<plume::RenderTextureView> createTextureView(const plume::RenderTextureViewDesc&) const override { return nullptr; }
  void setName(const std::string&) override {}
};
static unsigned failure_kind = 0;
static plume::RenderDevice* warp_device = nullptr;
std::unique_ptr<plume::RenderTexture> Device::CreateTexture(const plume::RenderTextureDesc& desc, const char*) {
  if (failure_kind == 1) return nullptr;
  if (warp_device) return warp_device->createTexture(desc);
  return std::make_unique<TestTexture>();
}
std::unique_ptr<plume::RenderTextureView> Device::CreateTextureView(
    const plume::RenderTexture&, const plume::RenderTextureViewDesc&, const char*) { return nullptr; }
std::unique_ptr<plume::RenderFramebuffer> Device::CreateFramebuffer(
    const plume::RenderFramebufferDesc&, const char*) { return nullptr; }
size_t EdramTargets::FramebufferKeyHash::operator()(const FramebufferKey&) const { return 0; }
bool EdramTargets::FramebufferKey::operator==(const FramebufferKey&) const { return false; }

struct ResolveFramebufferFailureTest {
  static bool Run(const std::filesystem::path& path, unsigned kind) {
    Device device;
    EdramTargets targets;
    ResolveCache cache;
    ResolveCache::Product product;
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "test GPU", "test build");
    targets.device_ = &device;
    targets.resolution_scale_ = Scale{80};
    cache.device_ = &device;
    cache.edram_ = &targets;
    failure_kind = kind;
    rex::log::LogCaptureSink sink;
    auto guard = rex::GetLogger().AddSink(sink);
    const auto before = sink.GetLatestSequence();
    if (kind == 0) {
      product.level_views.resize(1);
      product.level_framebuffers.resize(1);
      if (warp_device) {
        product.texture = warp_device->createTexture(plume::RenderTextureDesc::Texture2D(
            5120, 2880, 1, plume::RenderFormat::R8G8B8A8_UNORM, plume::RenderTextureFlag::RENDER_TARGET));
        if (!product.texture) return false;
        product.level_views[0] = product.texture->createTextureView(
            plume::RenderTextureViewDesc::Texture2D(plume::RenderFormat::R8G8B8A8_UNORM));
        if (!product.level_views[0]) return false;
      }
      if (cache.LevelFramebuffer(product, 0) != nullptr) return false;
    } else {
      product.key.width = 1280;
      product.key.height = 720;
      product.format = plume::RenderFormat::R8G8B8A8_UNORM;
      product.scale = Scale{80};
      const auto desc = plume::RenderTextureDesc::Texture2D(5120, 2880, 1, product.format,
                                                            plume::RenderTextureFlag::RENDER_TARGET);
      std::string why;
      if (cache.AllocateProductImages(product, desc, &why) || why.empty()) return false;
    }
    std::error_code error;
    output_fallback::Session next(path, "test GPU", "test build");
    if (next.Previous(5120, 2880, error) != output_fallback::Match::kYes || error) return false;
    const auto decision = output_guard::Choose(
        output_guard::RequestFor(5120, 2880, 1, true, false, false), 0, 20ull << 30, next);
    if (decision.reason != output_guard::Reason::kPreviousFailure ||
        decision.width != 3840 || decision.height != 2160) return false;
    std::vector<rex::log::CapturedMessage> messages;
    sink.CopySince(before, messages);
    unsigned matches = 0;
    for (const auto& message : messages)
      if (message.text.find("resolve product allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback") != std::string::npos) ++matches;
    return matches == 1;
  }
};
}  // namespace mcla::gpu

int main(int argc, char** argv) {
  OutputTestDirectory directory(argc, argv, "resolve-framebuffer-failure");
  if (directory.path().empty()) return 2;
  bool passed = true;
  for (unsigned kind = 0; kind < 3; ++kind) {
    const auto path = directory.path() / ("output-state-" + std::to_string(kind));
    const bool pass = mcla::gpu::ResolveFramebufferFailureTest::Run(path, kind);
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + ".lock", error);
    std::printf("resolve %s production failure: %s\n", kind == 0 ? "framebuffer" : kind == 1 ? "texture" : "view", pass ? "PASS" : "FAIL");
    passed &= pass;
  }
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  OutputWarpFixture warp;
  mcla::gpu::warp_device = warp.get();
  if (!mcla::gpu::warp_device) {
    std::puts("FAIL: WARP device unavailable");
    return 1;
  }
  for (unsigned kind = 0; kind < 3; ++kind) {
    const auto path = directory.path() / ("output-state-warp-" + std::to_string(kind));
    const bool pass = mcla::gpu::ResolveFramebufferFailureTest::Run(path, kind);
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + ".lock", error);
    std::printf("resolve WARP failure %u: %s\n", kind, pass ? "PASS" : "FAIL");
    passed &= pass;
  }
  mcla::gpu::warp_device = nullptr;
#endif
  return passed ? 0 : 1;
}

#include "device.h"
#include "frame_layers.h"
#include "output_test_directory.h"
#include "output_warp_fixture.h"
#include "output_memory.h"
#include "vulkan_pipeline_cache.h"

#include <rex/logging/logger.h>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace mcla::gpu {

Device::Device() = default;
Device::~Device() = default;
EdramTargets::~EdramTargets() = default;
FrameLayers::~FrameLayers() = default;
HostPasses::~HostPasses() = default;
HostPrecache::~HostPrecache() = default;
std::unique_ptr<plume::RenderFramebuffer> Device::CreateFramebuffer(
    const plume::RenderFramebufferDesc&, const char*) { return nullptr; }
size_t EdramTargets::FramebufferKeyHash::operator()(const FramebufferKey&) const { return 0; }
bool EdramTargets::FramebufferKey::operator==(const FramebufferKey&) const { return false; }

static unsigned allocations, releases, fail_at;
static plume::RenderDevice* warp_device = nullptr;
struct InventoryImage { std::string name; uint32_t width, height; uint64_t bytes; };
static bool inventory_active = false;
static std::vector<InventoryImage> inventory;
bool HostPasses::EnsureImage(HostImage& image, uint32_t width, uint32_t height, plume::RenderFormat format,
                             const char* name, plume::RenderTextureFlags flags, uint32_t) {
  if (++allocations == fail_at) return false;
  uint64_t bytes = uint64_t(width) * height *
      (format == plume::RenderFormat::R8G8B8A8_UNORM ? 4 : 0);
  if (warp_device) {
    image.texture = warp_device->createTexture(plume::RenderTextureDesc::Texture2D(width, height, 1, format, flags));
    image.width = width;
    image.height = height;
    if (!image.texture) return false;
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
    auto* texture = dynamic_cast<plume::D3D12Texture*>(image.texture.get());
    auto* device = dynamic_cast<plume::D3D12Device*>(warp_device);
    if (!texture || !texture->d3d || !device || !device->d3d) return false;
    const auto desc = texture->d3d->GetDesc();
    bytes = device->d3d->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
#endif
  }
  if (inventory_active) inventory.push_back({name, width, height, bytes});
  return true;
}
void HostPasses::ReleaseImage(HostImage& image) { ++releases; image = HostImage{}; }

struct FrameLayerFailureTest {
  static bool Inventory(uint32_t width, uint32_t height) {
    Device device;
    EdramTargets targets;
    FrameLayers layers;
    HostPasses passes;
    targets.device_ = &device;
    layers.edram_ = &targets;
    layers.passes_ = &passes;
    layers.host_width_ = width;
    layers.host_height_ = height;
    inventory.clear();
    inventory_active = true;
    allocations = fail_at = 0;
    const bool ready = layers.EnsureImages();
    inventory_active = false;
    if (!ready || inventory.size() != 2 ||
        inventory[0].name != "frame layers underlay" || inventory[1].name != "frame layers ui") {
      std::printf("FAIL: unexpected frame-layer inventory, got %zu images\n", inventory.size());
      return false;
    }
    uint64_t bytes = 0;
    for (const auto& image : inventory) {
      if (image.width != width || image.height != height || !image.bytes) return false;
      bytes += image.bytes;
    }
    const output_memory::Request request{width, height, width, height, 1, 4, true, false};
    const uint64_t allowance = output_memory::EstimateFor(request).layers;
    std::printf("frame layers %ux%u images=%zu allocated=%llu allowance=%llu %s\n",
                width, height, inventory.size(), (unsigned long long)bytes,
                (unsigned long long)allowance, warp_device ? "WARP" : "host");
    return bytes <= allowance;
  }

  static bool Run(const std::filesystem::path& path, unsigned failed_image) {
    Device device;
    EdramTargets targets;
    FrameLayers layers;
    HostPasses passes;
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "test GPU", "test build");
    targets.device_ = &device;
    targets.resolution_scale_ = Scale{80};
    layers.edram_ = &targets;
    layers.passes_ = &passes;
    layers.host_width_ = 5120;
    layers.host_height_ = 2880;
    allocations = releases = 0;
    fail_at = failed_image;
    rex::log::LogCaptureSink sink;
    auto guard = rex::GetLogger().AddSink(sink);
    const auto before = sink.GetLatestSequence();
    if (layers.EnsureImages() || allocations != failed_image || releases != 2) return false;
    std::error_code error;
    output_fallback::Session next(path, "test GPU", "test build");
    if (next.Previous(5120, 2880, error) != output_fallback::Match::kYes || error) return false;
    std::vector<rex::log::CapturedMessage> messages;
    sink.CopySince(before, messages);
    unsigned matches = 0;
    for (const auto& message : messages)
      if (message.text.find("UI layer allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback") != std::string::npos) ++matches;
    return matches == 1;
  }
};
}  // namespace mcla::gpu

int main(int argc, char** argv) {
  OutputTestDirectory directory(argc, argv, "frame-layer-failure");
  if (directory.path().empty()) return 2;
  bool passed = true;
  for (unsigned image = 1; image <= 2; ++image) {
    const auto path = directory.path() / ("output-state-" + std::to_string(image));
    const bool ok = mcla::gpu::FrameLayerFailureTest::Run(path, image);
    std::printf("UI layer image %u: %s\n", image, ok ? "PASS" : "FAIL");
    passed &= ok;
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + ".lock", error);
  }
  for (const auto [width, height] : {std::pair{3840u, 2160u}, std::pair{5120u, 2880u},
                                     std::pair{6016u, 3384u}})
    passed &= mcla::gpu::FrameLayerFailureTest::Inventory(width, height);
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  OutputWarpFixture warp;
  mcla::gpu::warp_device = warp.get();
  if (!mcla::gpu::warp_device) { std::puts("FAIL: WARP device unavailable"); return 1; }
  auto baseline = mcla::gpu::warp_device->createTexture(plume::RenderTextureDesc::Texture2D(
      5120, 2880, 1, plume::RenderFormat::R8G8B8A8_UNORM, plume::RenderTextureFlag::RENDER_TARGET));
  if (!baseline) return 1;
  for (unsigned image = 1; image <= 2; ++image) {
    const auto path = directory.path() / ("output-state-warp-" + std::to_string(image));
    const bool ok = mcla::gpu::FrameLayerFailureTest::Run(path, image);
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + ".lock", error);
    std::printf("UI layer WARP image %u: %s\n", image, ok ? "PASS" : "FAIL");
    passed &= ok;
  }
  for (const auto [width, height] : {std::pair{3840u, 2160u}, std::pair{5120u, 2880u},
                                     std::pair{6016u, 3384u}})
    passed &= mcla::gpu::FrameLayerFailureTest::Inventory(width, height);
  mcla::gpu::warp_device = nullptr;
#endif
  return passed ? 0 : 1;
}

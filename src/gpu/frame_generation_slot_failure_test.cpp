#include "device.h"
#include "frame_generation.h"
#include "host_passes.h"
#include "output_test_directory.h"
#include "output_guard.h"
#include "output_warp_fixture.h"
#include "output_memory.h"
#include "renderer_generated_args.h"
#include "thread_load.h"
#include "vulkan_pipeline_cache.h"

#include <rex/logging/logger.h>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace mcla::gpu {

Device::Device() = default;
Device::~Device() = default;
HostPasses::~HostPasses() = default;
EdramTargets::~EdramTargets() = default;
HostPrecache::~HostPrecache() = default;
FrameGeneration::FrameGeneration() = default;
FrameGeneration::~FrameGeneration() = default;
bool FrameGenerationWindowHidden() { return false; }
bool FrameGeneration::ImagesFailed(const char*, uint64_t) { return false; }
void FrameGeneration::PacerTimedOut(const char*, bool) {}
ThreadLoad& CurrentThreadLoad() { static thread_local ThreadLoad load; return load; }

static unsigned allocations, fail_at;
static plume::RenderDevice* warp_device = nullptr;
struct InventoryImage { std::string name; uint32_t width, height; uint64_t bytes; };
static bool inventory_active = false;
static std::vector<InventoryImage> inventory;
bool HostPasses::EnsureImage(HostImage& image, uint32_t width, uint32_t height, plume::RenderFormat format,
                             const char* name, plume::RenderTextureFlags flags, uint32_t) {
  if (++allocations == fail_at) return false;
  uint64_t pixel_bytes = format == plume::RenderFormat::R8G8B8A8_UNORM ? 4 :
                         format == plume::RenderFormat::R16G16B16A16_FLOAT ? 8 : 0;
  uint64_t bytes = uint64_t(width) * height * pixel_bytes;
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

struct FrameGenerationSlotFailureTest {
  static_assert(!std::is_default_constructible_v<FrameGeneration::GenerateArgs>);
  static bool Inventory(uint32_t width, uint32_t height, plume::RenderFormat present_format) {
    Device device;
    HostPasses passes;
    FrameGeneration generation;
    generation.device_ = &device;
    generation.passes_ = &passes;
    inventory.clear();
    inventory_active = true;
    allocations = fail_at = 0;
    bool ready = generation.EnsureGenerationImages(width, height, width, height,
        plume::RenderFormat::R16G16B16A16_FLOAT, plume::RenderTextureFlag::UNORDERED_ACCESS);
    for (uint32_t slot = 0; ready && slot < FrameGeneration::kSlots; ++slot) {
      generation.slot_cursor_ = slot;
      FrameGeneration::Pair pair;
      ready = generation.AcquireSlot(width, height, present_format, width, height, &pair);
    }
    inventory_active = false;
    if (!ready || inventory.size() != 3 + 2 * FrameGeneration::kSlots ||
        inventory[0].name != "frame generation scene" ||
        inventory[1].name != "frame generation output" ||
        inventory[2].name != "frame generation composed") {
      std::printf("FAIL: unexpected frame-generation inventory, got %zu images\n", inventory.size());
      return false;
    }
    uint64_t bytes = 0;
    for (size_t i = 0; i < inventory.size(); ++i) {
      const auto& image = inventory[i];
      if (image.width != width || image.height != height || !image.bytes ||
          (i >= 3 && image.name != "frame generation present image")) return false;
      bytes += image.bytes;
    }
    const output_memory::Request request{width, height, width, height, 1, 4, true, true};
    const uint64_t allowance = output_memory::EstimateFor(request).generation;
    std::printf("frame generation %ux%u images=%zu allocated=%llu allowance=%llu %s\n",
                width, height, inventory.size(), (unsigned long long)bytes,
                (unsigned long long)allowance, warp_device ? "WARP" : "host");
    return bytes <= allowance;
  }

  static bool Run(const std::filesystem::path& path, unsigned failed_image, bool generation_images) {
    Device device;
    HostPasses passes;
    FrameGeneration generation;
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "test GPU", "test build");
    generation.device_ = &device;
    generation.passes_ = &passes;
    allocations = 0;
    fail_at = failed_image;
    rex::log::LogCaptureSink sink;
    auto guard = rex::GetLogger().AddSink(sink);
    const auto before = sink.GetLatestSequence();
    FrameGeneration::Pair pair;
    EdramTargets targets;
    targets.resolution_scale_ = Scale{80};
    const FrameGeneration::GenerateArgs args = GeneratedPresentArgs(targets);
    const bool made = generation_images
        ? generation.EnsureGenerationImages(2560, 1440, args.output_width, args.output_height,
              plume::RenderFormat::R16G16B16A16_FLOAT, plume::RenderTextureFlag::UNORDERED_ACCESS)
        : generation.AcquireSlot(5120, 2880, plume::RenderFormat::R8G8B8A8_UNORM,
                                 5120, 2880, &pair);
    if (made || allocations != failed_image || !generation.slot_free_[0]) return false;
    std::error_code error;
    output_fallback::Session next(path, "test GPU", "test build");
    if (next.Previous(5120, 2880, error) != output_fallback::Match::kYes || error) return false;
    const auto decision = output_guard::Choose(
        output_guard::RequestFor(5120, 2880, 1, true, false, true), 0, 20ull << 30, next);
    if (decision.reason != output_guard::Reason::kPreviousFailure ||
        decision.width != 3840 || decision.height != 2160) return false;
    std::vector<rex::log::CapturedMessage> messages;
    sink.CopySince(before, messages);
    unsigned matches = 0;
    for (const auto& message : messages)
      if (message.text.find("frame generation image allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback") != std::string::npos) ++matches;
    return matches == 1;
  }
};
}  // namespace mcla::gpu

int main(int argc, char** argv) {
  OutputTestDirectory directory(argc, argv, "frame-generation-failure");
  if (directory.path().empty()) return 2;
  bool passed = true;
  for (unsigned group = 0; group != 2; ++group) {
    for (unsigned image = 1; image <= (group ? 3u : 2u); ++image) {
      const auto path = directory.path() / ("output-state-" + std::to_string(group) + "-" + std::to_string(image));
      const bool ok = mcla::gpu::FrameGenerationSlotFailureTest::Run(path, image, group != 0);
      std::printf("frame generation %s image %u: %s\n", group ? "generation" : "present", image, ok ? "PASS" : "FAIL");
      passed &= ok;
      std::error_code error;
      std::filesystem::remove(path, error);
      std::filesystem::remove(path.string() + ".lock", error);
    }
  }
  for (const auto [width, height] : {std::pair{3840u, 2160u}, std::pair{5120u, 2880u},
                                     std::pair{6016u, 3384u}}) {
    passed &= mcla::gpu::FrameGenerationSlotFailureTest::Inventory(
        width, height, plume::RenderFormat::R16G16B16A16_FLOAT);
  }
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  OutputWarpFixture warp;
  mcla::gpu::warp_device = warp.get();
  if (!mcla::gpu::warp_device) { std::puts("FAIL: WARP device unavailable"); return 1; }
  auto baseline = mcla::gpu::warp_device->createTexture(plume::RenderTextureDesc::Texture2D(
      5120, 2880, 1, plume::RenderFormat::R8G8B8A8_UNORM, plume::RenderTextureFlag::RENDER_TARGET));
  if (!baseline) return 1;
  for (unsigned group = 0; group != 2; ++group) {
    for (unsigned image = 1; image <= (group ? 3u : 2u); ++image) {
      const auto path = directory.path() / ("output-state-warp-" + std::to_string(group) + "-" + std::to_string(image));
      const bool ok = mcla::gpu::FrameGenerationSlotFailureTest::Run(path, image, group != 0);
      std::error_code error;
      std::filesystem::remove(path, error);
      std::filesystem::remove(path.string() + ".lock", error);
      std::printf("frame generation WARP %s image %u: %s\n", group ? "generation" : "present", image, ok ? "PASS" : "FAIL");
      passed &= ok;
    }
  }
  for (const auto [width, height] : {std::pair{3840u, 2160u}, std::pair{5120u, 2880u},
                                     std::pair{6016u, 3384u}}) {
    passed &= mcla::gpu::FrameGenerationSlotFailureTest::Inventory(
        width, height, plume::RenderFormat::R16G16B16A16_FLOAT);
  }
  mcla::gpu::warp_device = nullptr;
#endif
  return passed ? 0 : 1;
}

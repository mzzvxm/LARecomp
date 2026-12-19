#include "device.h"
#include "host_passes.h"
#include "output_test_directory.h"
#include "output_warp_fixture.h"
#include "temporal_output.h"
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
HostPasses::~HostPasses() = default;
HostPrecache::~HostPrecache() = default;
static unsigned attempted = 0;
static plume::RenderDevice* warp_device = nullptr;
bool HostPasses::EnsureImage(HostImage&, uint32_t width, uint32_t height, plume::RenderFormat format,
                             const char*, plume::RenderTextureFlags, uint32_t) {
  if (width == 5120 && height == 2880 && format == plume::RenderFormat::R16G16B16A16_FLOAT)
    ++attempted;
  return false;
}

struct TemporalOutputFailureTest {
  static bool Run(const std::filesystem::path& path) {
    Device device;
    HostPasses passes;
    HostImage image;
    if (warp_device) {
      image.texture = warp_device->createTexture(plume::RenderTextureDesc::Texture2D(
          3840, 2160, 1, plume::RenderFormat::R16G16B16A16_FLOAT,
          plume::RenderTextureFlag::UNORDERED_ACCESS));
      if (!image.texture) return false;
    }
    const auto* previous = image.texture.get();
    attempted = 0;
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "test GPU", "test build");
    rex::log::LogCaptureSink sink;
    auto guard = rex::GetLogger().AddSink(sink);
    const auto before = sink.GetLatestSequence();
    if (EnsureTemporalOutput(passes, device, image, 5120, 2880, plume::RenderTextureFlag::NONE) ||
        attempted != 1 || image.texture.get() != previous) return false;
    std::error_code error;
    output_fallback::Session next(path, "test GPU", "test build");
    if (next.Previous(5120, 2880, error) != output_fallback::Match::kYes || error) return false;
    std::vector<rex::log::CapturedMessage> messages;
    sink.CopySince(before, messages);
    unsigned matches = 0;
    for (const auto& message : messages)
      if (message.text.find("upscaler allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback") != std::string::npos) ++matches;
    return matches == 1;
  }
};
}  // namespace mcla::gpu

int main(int argc, char** argv) {
  OutputTestDirectory directory(argc, argv, "temporal-output-failure");
  if (directory.path().empty()) return 2;
  const auto path = directory.path() / "output-state";
  bool pass = mcla::gpu::TemporalOutputFailureTest::Run(path);
  std::error_code error;
  std::filesystem::remove(path, error);
  std::filesystem::remove(path.string() + ".lock", error);
  std::printf("temporal output production failure: %s\n", pass ? "PASS" : "FAIL");
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  OutputWarpFixture warp;
  mcla::gpu::warp_device = warp.get();
  if (!mcla::gpu::warp_device) { std::puts("FAIL: WARP device unavailable"); return 1; }
  const auto warp_path = directory.path() / "output-state-warp";
  const bool warp_pass = mcla::gpu::TemporalOutputFailureTest::Run(warp_path);
  std::filesystem::remove(warp_path, error);
  std::filesystem::remove(warp_path.string() + ".lock", error);
  std::printf("temporal output WARP production failure: %s\n", warp_pass ? "PASS" : "FAIL");
  pass &= warp_pass;
  mcla::gpu::warp_device = nullptr;
#endif
  return pass ? 0 : 1;
}

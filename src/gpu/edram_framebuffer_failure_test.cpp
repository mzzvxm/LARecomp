#include "device.h"
#include "edram.h"
#include "output_test_directory.h"
#include "vulkan_pipeline_cache.h"

#include <rex/logging/logger.h>
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
#include <plume_d3d12.h>
#endif

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace mcla::gpu {

// The allocator is the only substituted operation. The framebuffer caller,
// fallback writer, marker file, and log are the production implementations.
Device::Device() = default;
Device::~Device() = default;
EdramTargets::~EdramTargets() = default;
static bool inject_framebuffer_failure = true;
std::unique_ptr<plume::RenderFramebuffer> Device::CreateFramebuffer(
    const plume::RenderFramebufferDesc& desc, const char*) {
  return inject_framebuffer_failure || !device_ ? nullptr : device_->createFramebuffer(desc);
}
size_t EdramTargets::FramebufferKeyHash::operator()(const FramebufferKey&) const { return 0; }
bool EdramTargets::FramebufferKey::operator==(const FramebufferKey&) const { return false; }

struct EdramFramebufferFailureTest {
  static bool Run(const std::filesystem::path& path) {
    Device device;
    EdramTargets targets;
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "test GPU", "test build");
    targets.device_ = &device;
    targets.resolution_scale_ = Scale{80};
    rex::log::LogCaptureSink sink;
    auto guard = rex::GetLogger().AddSink(sink);
    const auto before = sink.GetLatestSequence();
    if (targets.Framebuffer(nullptr, 0, nullptr) != nullptr) return false;
    std::error_code error;
    output_fallback::Session next(path, "test GPU", "test build");
    if (next.Previous(5120, 2880, error) != output_fallback::Match::kYes || error) return false;
    std::vector<rex::log::CapturedMessage> messages;
    sink.CopySince(before, messages);
    unsigned matches = 0;
    for (const auto& message : messages)
      if (message.text.find("framebuffer allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback") != std::string::npos) ++matches;
    return matches == 1;
  }
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  static inline bool warp_selected = false;
  static void UseWarp(void*, ID3D12Device8** device) {
    IDXGIFactory4* factory = nullptr;
    IDXGIAdapter* adapter = nullptr;
    ID3D12Device8* software = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
        SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&software)))) {
      (*device)->Release();
      *device = software;
      warp_selected = true;
    }
    if (adapter) adapter->Release();
    if (factory) factory->Release();
  }

  static bool RunWarp(const std::filesystem::path& path) {
    plume::D3D12InterfaceHooks hooks;
    hooks.upgradeDevice = UseWarp;
    auto api = plume::CreateD3D12Interface(hooks);
    Device device;
    device.device_ = api ? api->createDevice("") : nullptr;
    if (!device.device_ || !warp_selected) return false;
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "WARP", "test build");
    EdramTargets::Target color;
    EdramTargets targets;
    targets.device_ = &device;
    targets.resolution_scale_ = Scale{80};
    color.texture = device.device_->createTexture(plume::RenderTextureDesc::Texture2D(
        5120, 2880, 1, plume::RenderFormat::R8G8B8A8_UNORM, plume::RenderTextureFlag::RENDER_TARGET));
    if (!color.texture) return false;
    EdramTargets::Target* colors[] = {&color};
    inject_framebuffer_failure = false;
    auto* previous = targets.Framebuffer(colors, 1, nullptr);
    if (!previous) return false;
    color.generation++;
    inject_framebuffer_failure = true;
    rex::log::LogCaptureSink sink;
    auto guard = rex::GetLogger().AddSink(sink);
    const auto before = sink.GetLatestSequence();
    if (targets.Framebuffer(colors, 1, nullptr) || targets.framebuffers_.size() != 1) return false;
    std::error_code error;
    output_fallback::Session next(path, "WARP", "test build");
    if (next.Previous(5120, 2880, error) != output_fallback::Match::kYes || error) return false;
    std::vector<rex::log::CapturedMessage> messages;
    sink.CopySince(before, messages);
    for (const auto& message : messages)
      if (message.text.find("framebuffer allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback") != std::string::npos) return true;
    return false;
  }
#endif
};
}  // namespace mcla::gpu

int main(int argc, char** argv) {
  OutputTestDirectory directory(argc, argv, "framebuffer-failure");
  if (directory.path().empty()) return 2;
  const auto path = directory.path() / "output-state";
  bool pass = mcla::gpu::EdramFramebufferFailureTest::Run(path);
  std::error_code error;
  std::filesystem::remove(path, error);
  std::filesystem::remove(path.string() + ".lock", error);
  std::printf("framebuffer production failure: %s\n", pass ? "PASS" : "FAIL");
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  const auto warp_path = directory.path() / "output-state-warp";
  const bool warp_pass = mcla::gpu::EdramFramebufferFailureTest::RunWarp(warp_path);
  std::filesystem::remove(warp_path, error);
  std::filesystem::remove(warp_path.string() + ".lock", error);
  std::printf("framebuffer production failure on WARP: %s\n", warp_pass ? "PASS" : "FAIL");
  pass &= warp_pass;
#endif
  return pass ? 0 : 1;
}

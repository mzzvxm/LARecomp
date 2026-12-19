#include "device.h"
#include "edram.h"
#include "output_test_directory.h"
#include "output_guard.h"
#include "output_warp_fixture.h"
#include "vulkan_pipeline_cache.h"
#include "descriptors.h"
#include "gpu.h"
#include "xess_sr.h"

#include <rex/logging/logger.h>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace mcla::gpu {
Device::Device() = default;
Device::~Device() = default;
void Device::NoteReleased(uint64_t) {}
namespace gpu_class { GpuClass Current() { return GpuClass::kLow; } }
namespace gpu_class { std::string AutoLabel(Effect) { return {}; } }
// No side-view matches in this fixture: it exercises the main output target.
const SideViewRule kShadowRule{};
const SideViewRule kEnvRule{};
const SideViewRule kReflectionRule{};
const SideViewRule kUiMapRule{};
const SideViewRule kFoliageImpostorRule{};
void BindlessHeap::ReleaseTexture(uint32_t, TextureDimension) {}
uint32_t BindlessHeap::AllocateTexture(const plume::RenderTexture&, const plume::RenderTextureView&) { return ~0u; }
std::unique_ptr<plume::RenderQueryPool> Device::CreateQueryPool(uint32_t, const char*, plume::RenderQueryType) { return nullptr; }
const uint64_t* Device::ReadQueryResults(plume::RenderQueryPool*) { return nullptr; }
std::unique_ptr<plume::RenderTextureView> Device::CreateTextureView(
    const plume::RenderTexture&, const plume::RenderTextureViewDesc&, const char*) { return nullptr; }
const char* UpscalerName(Upscaler) { return "test"; }
const ModeInfo& ModeInfoOf(Upscaler, UpscaleMode) {
  static const ModeInfo mode{"test", "test", 100, 1.0};
  return mode;
}
StartUpscale GetStartUpscale() { return {}; }
bool MsaaKeptUnderUpscaler() { return false; }
std::optional<XeSSInputLimits> ReadXeSSInputLimits(UpscaleExtent, UpscaleMode) { return std::nullopt; }
std::unique_ptr<plume::RenderFramebuffer> Device::CreateFramebuffer(
    const plume::RenderFramebufferDesc&, const char*) { return nullptr; }
static unsigned attempted = 0;
static plume::RenderDevice* warp_device = nullptr;
struct TestTexture final : plume::RenderTexture {
  std::unique_ptr<plume::RenderTextureView> createTextureView(const plume::RenderTextureViewDesc&) const override { return nullptr; }
  void setName(const std::string&) override {}
};
std::unique_ptr<plume::RenderTexture> Device::CreateTexture(const plume::RenderTextureDesc&, const char*) {
  ++attempted;
  return nullptr;
}
struct EdramTargetFailureTest {
  static bool Run(const std::filesystem::path& path, unsigned kind) {
    Device device;
    EdramTargets targets;
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "test GPU", "test build");
    targets.device_ = &device;
    targets.resolution_scale_ = Scale{kind == 3 ? 60u : 80u};
    targets.scene_scale_ = targets.resolution_scale_;
    targets.scene_decided_ = true;
    EdramKey key;
    key.pitch = 1280;
    plume::RenderTexture* previous = nullptr;
    if (kind != 0 && kind != 6) {
      auto target = std::make_unique<EdramTargets::Target>();
      target->key = key;
      target->scale = targets.resolution_scale_;
      target->height = 32;
      if (kind == 4 || kind == 5) target->side_view = SideView::kReflection;
      if (kind == 2 || kind == 3 || kind == 5) {
        std::unique_ptr<plume::RenderTexture> texture;
        if (warp_device) {
          texture = warp_device->createTexture(plume::RenderTextureDesc::Texture2D(
              3840, 2160, 1, plume::RenderFormat::R8G8B8A8_UNORM,
              plume::RenderTextureFlag::RENDER_TARGET));
        } else {
          texture = std::make_unique<TestTexture>();
        }
        if (!texture) return false;
        previous = texture.get();
        target->texture = std::move(texture);
      }
      targets.targets_.emplace(key, std::move(target));
    }
    rex::log::LogCaptureSink sink;
    auto guard = rex::GetLogger().AddSink(sink);
    const auto before = sink.GetLatestSequence();
    bool unset = false;
    attempted = 0;
    if (kind == 3) {
      // The failed allocation returns before either frame object is used.
      targets.frames_ = reinterpret_cast<FrameRing*>(1);
      auto* list = reinterpret_cast<plume::RenderCommandList*>(1);
      if (targets.SetScales(Scale{80}, Scale{80}, list) || attempted != 1 ||
          targets.resolution_scale_ != Scale{60} || targets.targets_.at(key)->texture.get() != previous) return false;
      targets.frames_ = nullptr;
    } else {
      auto* result = targets.Get(key, 720, kind == 6 ? Scale{} : Scale{80}, 0, nullptr, &unset);
      if (attempted != 1 || ((kind == 2 || kind == 5)
          ? !result || result->texture.get() != previous : result != nullptr)) return false;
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
    for (const auto& message : messages)
      if (message.text.find("render target allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback") != std::string::npos) return true;
    return false;
  }
};
}
int main(int argc, char** argv) {
  OutputTestDirectory directory(argc, argv, "edram-target-failure");
  if (directory.path().empty()) return 2;
  bool passed = true;
  const char* names[] = {"first use", "remake", "grow", "retarget",
                         "side remake", "side grow", "unscaled first use"};
  for (unsigned kind = 0; kind < 7; ++kind) {
    const auto path = directory.path() / ("output-state-" + std::to_string(kind));
    const bool pass = mcla::gpu::EdramTargetFailureTest::Run(path, kind);
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + ".lock", error);
    std::printf("EDRAM %s production failure: %s\n", names[kind], pass ? "PASS" : "FAIL");
    passed &= pass;
  }
#if defined(_WIN32) && defined(LARECOMP_GPU_HAS_D3D12)
  OutputWarpFixture warp;
  mcla::gpu::warp_device = warp.get();
  if (!mcla::gpu::warp_device) { std::puts("FAIL: WARP device unavailable"); return 1; }
  auto baseline = mcla::gpu::warp_device->createTexture(plume::RenderTextureDesc::Texture2D(
      5120, 2880, 1, plume::RenderFormat::R8G8B8A8_UNORM, plume::RenderTextureFlag::RENDER_TARGET));
  if (!baseline) return 1;
  for (unsigned kind = 0; kind < 7; ++kind) {
    const auto path = directory.path() / ("output-state-warp-" + std::to_string(kind));
    const bool pass = mcla::gpu::EdramTargetFailureTest::Run(path, kind);
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + ".lock", error);
    std::printf("EDRAM WARP %s production failure: %s\n", names[kind], pass ? "PASS" : "FAIL");
    passed &= pass;
  }
  mcla::gpu::warp_device = nullptr;
#endif
  return passed ? 0 : 1;
}

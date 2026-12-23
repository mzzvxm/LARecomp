#include "device.h"
#include "edram.h"
#include "gbuffer.h"
#include "hdr_scene.h"
#include "host_passes.h"
#include "output_guard.h"
#include "output_test_directory.h"
#include "pass_timing.h"
#include "post.h"
#include "present.h"
#include "temporal_mv.h"
#include "upscaler_masks.h"
#include "vulkan_pipeline_cache.h"

#include <rex/logging/logger.h>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <vector>

namespace mcla::gpu {

Device::Device() = default;
Device::~Device() = default;
EdramTargets::~EdramTargets() = default;
HostPasses::~HostPasses() = default;
HostPrecache::~HostPrecache() = default;
FrameLayers::~FrameLayers() = default;
BackgroundBuild::~BackgroundBuild() = default;
void BackgroundBuild::Join() {}
static bool allocation_succeeds = false;
static unsigned succeed_before_failure = 0;
bool HostPasses::EnsureImage(HostImage&, uint32_t, uint32_t, plume::RenderFormat,
                             const char*, plume::RenderTextureFlags, uint32_t) {
  if (allocation_succeeds) return true;
  if (succeed_before_failure) { --succeed_before_failure; return true; }
  return false;
}
void HostMrtPair::Release(HostPasses&) {}
void HostPasses::ReleaseImage(HostImage&) {}
void HostPasses::RetireFramebuffer(std::unique_ptr<plume::RenderFramebuffer>) {}
std::unique_ptr<plume::RenderFramebuffer> HostPasses::CreateFramebuffer(
    const plume::RenderTexture*, const plume::RenderTexture*, const char*) { return {}; }
void HostPasses::DrawInto(plume::RenderCommandList*, HostImage&, const plume::RenderPipeline*,
                          const void*, uint32_t, bool, const plume::RenderPipelineLayout*) const {}
void PassTiming::Mark(plume::RenderCommandList*, std::string_view) {}
void EdramTargets::RetireFramebuffersWithExtra(const plume::RenderTexture*) {}
void EdramTargets::DestroyFramebuffersWithExtra(const plume::RenderTexture*) {}
// The unused framebuffer function is linked in the same file as the recorder.
std::unique_ptr<plume::RenderFramebuffer> Device::CreateFramebuffer(
    const plume::RenderFramebufferDesc&, const char*) { return {}; }
size_t EdramTargets::FramebufferKeyHash::operator()(const FramebufferKey&) const { return 0; }
bool EdramTargets::FramebufferKey::operator==(const FramebufferKey&) const { return false; }

struct HostOutputImageFailureTest {
#if !defined(_WIN32)
  static bool AaImage(const std::filesystem::path& path, unsigned failing) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    PostAa aa;
    Setup(device, targets, passes, path);
    aa.passes_ = &passes;
    succeed_before_failure = failing;
    if (aa.EnsureAaImages(PostAa::Mode::kSmaa, 2560, 1440)) return false;
    return Recorded(path);
  }
  struct Texture : plume::RenderTexture {
    std::unique_ptr<plume::RenderTextureView> createTextureView(
        const plume::RenderTextureViewDesc&) const override { return {}; }
    void setName(const std::string&) override {}
  };
#endif
  static void Setup(Device& device, EdramTargets& targets, HostPasses& passes,
                    const std::filesystem::path& path, Scale output = Scale{80}) {
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "test GPU", "test build");
    targets.device_ = &device;
    targets.resolution_scale_ = output;
    passes.output_targets_ = &targets;
    allocation_succeeds = false;
    succeed_before_failure = 0;
  }
  static bool Recorded(const std::filesystem::path& path) {
    std::error_code error;
    output_fallback::Session next(path, "test GPU", "test build");
    return next.Previous(5120, 2880, error) == output_fallback::Match::kYes && !error;
  }
#if !defined(_WIN32)
  static bool ResolvedMask(const std::filesystem::path& path, unsigned layer) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    UpscalerMasks masks;
    Setup(device, targets, passes, path);
    masks.passes_ = &passes;
    if (masks.EnsureResolvedMask(layer, 2560, 1440)) return false;
    return Recorded(path);
  }
  static bool MaskFramebuffer(const std::filesystem::path& path) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    UpscalerMasks masks;
    EdramTargets::Target depth;
    depth.texture = std::make_unique<Texture>();
    Setup(device, targets, passes, path);
    masks.passes_ = &passes;
    masks.layers_[0].coverage.texture = std::make_unique<Texture>();
    if (masks.DepthFramebuffer(UpscalerMasks::Layer::kReactive, targets, depth)) return false;
    return Recorded(path);
  }
  static bool TemporalImage(const std::filesystem::path& path, unsigned failing) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    TemporalMotion motion;
    Setup(device, targets, passes, path);
    motion.passes_ = &passes;
    succeed_before_failure = failing;
    if (motion.EnsureFrameImages(0, 2560, 1440)) return false;
    return Recorded(path);
  }
  struct Pipeline : plume::RenderPipeline {
    void setName(const std::string&) override {}
    plume::RenderPipelineProgram getProgram(const std::string&) const override { return {}; }
  };
  static bool HdrImage(const std::filesystem::path& path) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    FrameLayers layers;
    HdrScene scene;
    Setup(device, targets, passes, path);
    scene.passes_ = &passes;
    scene.layers_ = &layers;
    scene.pipeline_ = std::make_unique<Pipeline>();
    if (scene.Compose(nullptr, {}, 2560, 1440)) return false;
    return Recorded(path);
  }
  static bool GammaImage(const std::filesystem::path& path) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    PresentPass present;
    Setup(device, targets, passes, path);
    present.passes_ = &passes;
    present.ramped_pipeline_ = std::make_unique<Pipeline>();
    present.source_width_ = 1280;
    present.source_height_ = 720;
    present.fit_.w = 5120;
    present.fit_.h = 2880;
    present.PrepareRamped(nullptr);
    return present.stats_.ramped_failed == 1 && Recorded(path);
  }
  static bool FsrIntermediate(const std::filesystem::path& path) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    PresentPass present;
    Setup(device, targets, passes, path);
    present.passes_ = &passes;
    if (present.EnsureIntermediate(0, 2560, 1440)) return false;
    return Recorded(path);
  }
  static bool MaskCoverage(const std::filesystem::path& path, UpscalerMasks::Layer layer) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    UpscalerMasks masks;
    Setup(device, targets, passes, path);
    masks.passes_ = &passes;
    masks.initialized_ = true;
    bool clear = true;
    if (masks.Target(layer, 2560, 1440, 1, &clear) || clear) return false;
    return Recorded(path);
  }
  static bool GBufferPlane(const std::filesystem::path& path, unsigned plane) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    GBuffer gbuffer;
    Setup(device, targets, passes, path);
    gbuffer.passes_ = &passes;
    gbuffer.edram_ = &targets;
    gbuffer.plan_.attached = 1u << plane;
    if (gbuffer.EnsureImages(2560, 1440, 1)) return false;
    return Recorded(path);
  }
#endif
  static bool Run(const std::filesystem::path& path, output_fallback::Kind kind,
                  const char* name, bool success, Scale output) {
    Device device;
    EdramTargets targets;
    HostPasses passes;
    HostImage image;
    Setup(device, targets, passes, path, output);
    allocation_succeeds = success;
    rex::log::LogCaptureSink sink;
    auto guard = rex::GetLogger().AddSink(sink);
    const auto before = sink.GetLatestSequence();
    const bool made = passes.EnsureOutputImage(kind, image, 2560, 1440,
                                                plume::RenderFormat::R8G8B8A8_UNORM, name);
    std::error_code error;
    output_fallback::Session next(path, "test GPU", "test build");
    const auto found = next.Previous(5120, 2880, error);
    if (error || made != success) return false;
    if (success || output != Scale{80}) return found == output_fallback::Match::kNo;
    if (found != output_fallback::Match::kYes) return false;
    std::vector<rex::log::CapturedMessage> messages;
    sink.CopySince(before, messages);
    const std::string expected = std::string(output_fallback::Name(kind)) +
        " allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback";
    unsigned logged = 0;
    for (const auto& message : messages) logged += message.text.find(expected) != std::string::npos;
    if (logged != 1) return false;
    const auto choice = output_guard::Choose(
        output_guard::RequestFor(5120, 2880, 1, true, false, true), 0, 20ull << 30, next);
    return choice.reason == output_guard::Reason::kPreviousFailure &&
           choice.width == 3840 && choice.height == 2160;
  }
};
}  // namespace mcla::gpu

int main(int argc, char** argv) {
  using namespace mcla::gpu;
  OutputTestDirectory directory(argc, argv, "host-output-image-failure");
  if (directory.path().empty()) return 2;
  struct Case { const char* name; output_fallback::Kind kind; };
  const Case cases[] = {
      {"target allocation", output_fallback::Kind::kTarget},
      {"upscaler allocation", output_fallback::Kind::kUpscaler},
  };
  bool all = true;
  unsigned case_number = 0;
  const auto check = [&](const std::string& name, auto run) {
    const auto path = directory.path() / ("output-state-" + std::to_string(case_number++));
    const bool pass = run(path);
    std::printf("%s: %s\n", name.c_str(), pass ? "PASS" : "FAIL");
    all &= pass;
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.string() + ".lock", error);
  };
#if !defined(_WIN32)
  for (unsigned image = 0; image != 3; ++image) {
    check("AA image " + std::to_string(image) + " production allocation",
          [&](const auto& path) { return HostOutputImageFailureTest::AaImage(path, image); });
  }
  for (unsigned layer = 0; layer != 2; ++layer) {
    check("resolved mask " + std::to_string(layer) + " production allocation",
          [&](const auto& path) { return HostOutputImageFailureTest::ResolvedMask(path, layer); });
  }
  check("mask framebuffer production caller", HostOutputImageFailureTest::MaskFramebuffer);
  for (unsigned image = 0; image != 2; ++image) {
    check("temporal image " + std::to_string(image) + " production caller",
          [&](const auto& path) { return HostOutputImageFailureTest::TemporalImage(path, image); });
  }
  check("HDR scene production caller", HostOutputImageFailureTest::HdrImage);
  check("gamma image production caller", HostOutputImageFailureTest::GammaImage);
  check("FSR1 intermediate production caller", HostOutputImageFailureTest::FsrIntermediate);
  for (unsigned layer = 0; layer != 2; ++layer) {
    check("mask coverage " + std::to_string(layer) + " production caller", [&](const auto& path) {
      return HostOutputImageFailureTest::MaskCoverage(path, UpscalerMasks::Layer(layer));
    });
  }
  for (unsigned plane = 0; plane < gbuffer::kPlaneCount; ++plane) {
    check("G-buffer plane " + std::to_string(plane) + " production caller",
          [&](const auto& path) { return HostOutputImageFailureTest::GBufferPlane(path, plane); });
  }
#else
  std::printf("Individual production callers: not built on Windows\n");
#endif
  for (const auto& item : cases) {
    check(item.name, [&](const auto& path) {
      return HostOutputImageFailureTest::Run(path, item.kind, item.name, false, Scale{80});
    });
  }
  check("successful allocation", [&](const auto& path) {
    return HostOutputImageFailureTest::Run(path, output_fallback::Kind::kTarget, "success", true, Scale{80});
  });
  check("4K allocation failure", [&](const auto& path) {
    return HostOutputImageFailureTest::Run(path, output_fallback::Kind::kTarget, "4K", false, Scale{60});
  });
  return all ? 0 : 1;
}

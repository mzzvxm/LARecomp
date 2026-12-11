#include "settings/runtime_defaults.h"

#include <cstdio>
#include <filesystem>
#include <string>

#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/types.h>
#if defined(LARECOMP_MAC_NATIVE_ONLY)
#include "settings/mac_renderer.h"
#endif

namespace {

// The SDK's kernel library owns the real setting. Use its name, type, default and range in the real registry.
class RuntimeSettings final : public rex::SettingOwner {
 public:
  RuntimeSettings() : SettingOwner("runtime") {}
  REX_SETTING(rex::u32, title_memory_mb, 480, "Title memory in MiB, 0 removes the cap", rex::Range{0, 512},
              rex::kLockedInGame);
};

#if defined(__APPLE__)
class UpscaleSettings final : public rex::SettingOwner {
 public:
  UpscaleSettings() : SettingOwner("larecomp") {}
  REX_SETTING(std::string, mcla_gpu_upscaler, "off", "Upscaler");
  REX_SETTING(std::string, mcla_gpu_metalfx_mode, "native_aa", "MetalFX mode");
};
#endif

#if defined(LARECOMP_MAC_NATIVE_ONLY)
class GpuSettings final : public rex::SettingOwner {
 public:
  GpuSettings() : SettingOwner("gpu") {}
  REX_SETTING(std::string, driver, "larecomp", "GPU driver");
};
#endif

bool Check(bool condition, const char* description) {
  std::printf("%s %s\n", condition ? "PASS" : "FAIL", description);
  return condition;
}

}  // namespace

int main() {
  auto& registry = rex::GetSettingsRegistry();
  RuntimeSettings runtime;
  if (!Check(registry.Register(runtime).has_value(), "register runtime settings")) return 1;
#if defined(__APPLE__)
  UpscaleSettings upscale;
  if (!Check(registry.Register(upscale).has_value(), "register upscaler settings")) return 1;
  registry.AddAlias("mcla_gpu_upscaler", "larecomp.mcla_gpu_upscaler");
  registry.AddAlias("mcla_gpu_metalfx_mode", "larecomp.mcla_gpu_metalfx_mode");
#endif

  bool applied = true;
  larecomp::settings::ApplyRuntimeDefaults([&](const char* name, const char* value) {
    applied &= registry.SetText(rex::SettingLayer::kTitle, name, value).has_value();
  });
  bool passed = Check(applied && runtime.title_memory_mb.Get() == 512 &&
                          runtime.title_memory_mb.GetLayer() == rex::SettingLayer::kTitle,
                      "the game's default title memory cap is 512 MiB");
#if defined(LARECOMP_MAC_NATIVE_ONLY)
  GpuSettings gpu;
  passed &= Check(registry.Register(gpu).has_value(), "register GPU driver");
  passed &= Check(registry.SetText(rex::SettingLayer::kFile, "gpu.driver", "vulkan").has_value(),
                  "load saved Vulkan driver");
  std::string warned;
  passed &= Check(larecomp::settings::LockMacNativeRenderer(registry, [&](const auto& value) { warned = value; }).has_value() &&
                      warned == "vulkan" && gpu.driver.Get() == "larecomp",
                  "saved Vulkan driver reports and falls back to native");
  (void)registry.SetText(rex::SettingLayer::kFile, "gpu.driver", "vulkan");
  passed &= Check(gpu.driver.Get() == "larecomp", "SDK file reload cannot restore Vulkan");
  registry.Unregister(gpu);
#endif
#if defined(__APPLE__)
  passed &= Check(upscale.mcla_gpu_upscaler.Get() == "metalfx" &&
                      upscale.mcla_gpu_metalfx_mode.Get() == "quality",
                  "macOS defaults to MetalFX Quality");
  const auto apple_config = std::filesystem::path(__FILE__).parent_path() / "testdata" / "runtime" / "apple.toml";
  passed &= Check(registry.Load(apple_config, rex::SettingLayer::kFile).has_value() &&
                      upscale.mcla_gpu_upscaler.Get() == "off" && upscale.mcla_gpu_metalfx_mode.Get() == "native_aa",
                  "saved choices override macOS defaults");
  registry.Unregister(upscale);
#endif
  const auto config = std::filesystem::path(__FILE__).parent_path() / "testdata" / "runtime" / "larecomp.toml";
  const auto loaded = registry.Load(config, rex::SettingLayer::kFile);
  passed &= Check(loaded && runtime.title_memory_mb.Get() == 496 &&
                      runtime.title_memory_mb.GetLayer() == rex::SettingLayer::kFile,
                  "larecomp.toml can set another cap");
  registry.Unregister(runtime);
  return passed ? 0 : 1;
}

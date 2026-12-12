#include "settings/runtime_defaults.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/types.h>
#include "settings/mac_renderer.h"
#if defined(__APPLE__)
#include "settings/generated/settings_gpu.h"
#endif

namespace {

// The SDK's kernel library owns the real setting. Use its name, type, default and range in the real registry.
class RuntimeSettings final : public rex::SettingOwner {
 public:
  RuntimeSettings() : SettingOwner("runtime") {}
  REX_SETTING(rex::u32, title_memory_mb, 480, "Title memory in MiB, 0 removes the cap", rex::Range{0, 512},
              rex::kLockedInGame);
};

class GpuSettings final : public rex::SettingOwner {
 public:
  GpuSettings() : SettingOwner("gpu") {}
  REX_SETTING(std::string, driver, "larecomp", "GPU driver");
};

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
  larecomp::settings::GPUSettings upscale;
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
  using larecomp::settings::BatchMode;
  constexpr std::array modes{BatchMode::kNone, BatchMode::kBuildShaderPacks, BatchMode::kPrecachePipelines,
                             BatchMode::kBuildCityPack, BatchMode::kBuildCityHit, BatchMode::kCheckCityHit,
                             BatchMode::kProbeMachine};
  constexpr std::array names{"game", "shader packs", "pipeline precache", "city pack", "city hit",
                             "check city hit", "machine probe"};
  for (size_t i = 0; i < modes.size(); ++i) {
    for (const char* saved : {"vulkan", "any", "none", "larecomp"}) {
      GpuSettings gpu;
      bool ok = registry.Register(gpu).has_value();
      ok &= registry.SetText(rex::SettingLayer::kFile, "gpu.driver", saved).has_value();
      std::string warned;
      ok &= larecomp::settings::LockMacNativeRenderer(registry, modes[i],
                                                      [&](const auto& value) { warned = value; }).has_value();
      const char* expected = modes[i] == BatchMode::kNone ? "larecomp" : "none";
      ok &= gpu.driver.Get() == expected;
      if (modes[i] == BatchMode::kNone) ok &= warned == (std::string(saved) == "larecomp" ? "" : saved);
      (void)registry.SetText(rex::SettingLayer::kFile, "gpu.driver", saved);
      ok &= gpu.driver.Get() == expected;
      (void)registry.SetText(rex::SettingLayer::kEnvironment, "gpu.driver", saved);
      ok &= gpu.driver.Get() == expected;
      (void)registry.SetText(rex::SettingLayer::kCommandLine, "gpu.driver", saved);
      ok &= gpu.driver.Get() == expected;
      std::printf("%s native-only %s with saved %s and later settings layers\n", ok ? "PASS" : "FAIL", names[i], saved);
      passed &= ok;
      registry.Unregister(gpu);
    }
  }
  {
    const auto file = std::filesystem::temp_directory_path() /
        ("larecomp-native-renderer-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".toml");
    const std::string original = "[gpu]\ndriver = \"vulkan\"\n";
    { std::ofstream output(file, std::ios::binary); output << original; }
    GpuSettings gpu;
    bool ok = registry.Register(gpu).has_value();
    ok &= registry.Load(file, rex::SettingLayer::kFile).has_value();
    ok &= larecomp::settings::LockMacNativeRenderer(registry, BatchMode::kBuildShaderPacks,
                                                    [](const auto&) {}).has_value();
    ok &= gpu.driver.Get() == "none";
    std::ifstream input(file, std::ios::binary);
    const std::string contents((std::istreambuf_iterator<char>(input)), {});
    ok &= contents == original;
    input.close();
    std::filesystem::remove(file);
    passed &= Check(ok, "batch lock leaves the player's settings file unchanged");
    registry.Unregister(gpu);
  }
#if defined(__APPLE__)
  const auto empty_config = std::filesystem::temp_directory_path() /
      ("larecomp-empty-settings-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".toml");
  { std::ofstream output(empty_config, std::ios::binary); }
  passed &= Check(registry.Load(empty_config, rex::SettingLayer::kFile).has_value() &&
                      upscale.mcla_gpu_frame_generation.Get() == "off",
                  "a fresh macOS settings file leaves frame generation off");
  std::filesystem::remove(empty_config);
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

#include "settings/runtime_defaults.h"
#include "gpu/pipeline_startup_samples.h"
#include "gpu/upscale_modes.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/types.h>
#include "settings/mac_renderer.h"
#include "settings/generated/settings_gpu.h"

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

  using larecomp::settings::BatchMode;
  bool applied = true;
  const bool batch_returned = larecomp::settings::ApplyStartupDefaults([&](const char* name, const std::string& value) {
    if (std::string_view(name) == "runtime.title_memory_mb") {
      applied &= registry.SetText(rex::SettingLayer::kTitle, name, value).has_value();
    }
  }, BatchMode::kNone);
  bool passed = Check(applied && !batch_returned && runtime.title_memory_mb.Get() == 512 &&
                          runtime.title_memory_mb.GetLayer() == rex::SettingLayer::kTitle,
                      "the game's default title memory cap is 512 MiB");
  // The title layer must not replace a saved choice. Use the same mode-dependent defaults and
  // sample-list function as the app and the pipeline prebuild.
  const auto startup = [](BatchMode mode, bool apple, const std::string& saved) {
    std::map<std::string, std::string> title;
    const bool returned = larecomp::settings::ApplyStartupDefaults(
        [&](const char* name, const std::string& value) { title[name] = value; }, mode, apple);
    const std::string upscaler = saved.empty() ? (title.contains("mcla_gpu_upscaler")
        ? title.at("mcla_gpu_upscaler") : "off") : saved;
    mcla::gpu::Upscaler choice{};
    bool available = mcla::gpu::upscale_modes::ParseUpscaler(upscaler, &choice) &&
                     mcla::gpu::upscale_modes::HasStartupPath(choice);
#if !defined(__APPLE__)
    // Exercise the other platform's default even when this program runs on Windows or Linux.
    if (apple && upscaler == "metalfx") available = true;
#endif
    return std::tuple{mcla::gpu::PipelineStartupSamples(2, available), title, returned};
  };
  for (bool apple : {false, true}) {
    for (const std::string saved : {std::string{}, std::string{"off"}, std::string{"fsr31"}}) {
      const auto game = startup(BatchMode::kNone, apple, saved);
      const auto batch = startup(BatchMode::kPrecachePipelines, apple, saved);
      const std::vector<uint32_t> expected = (saved == "fsr31" || (apple && saved.empty()))
          ? std::vector<uint32_t>{2, 1} : std::vector<uint32_t>{2};
      passed &= Check(std::get<0>(game) == expected && std::get<0>(batch) == expected &&
                          !std::get<2>(game) && std::get<2>(batch) &&
                          std::get<1>(batch).at("gpu.driver") == "none" &&
                          !std::get<1>(batch).contains("runtime.title_memory_mb") &&
                          (!apple || std::get<1>(game).at("mcla_gpu_metalfx_mode") == "quality"),
                      apple ? "Mac prebuild and game choose the same startup samples"
                            : "Windows prebuild and game choose the same startup samples");
    }
  }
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
  larecomp::settings::GPUSettings upscale;
  const bool upscale_registered = registry.Register(upscale).has_value();
  if (!Check(upscale_registered, "register generated GPU settings")) return 1;
  registry.AddAlias("mcla_gpu_upscaler", "larecomp.mcla_gpu_upscaler");
  registry.AddAlias("mcla_gpu_metalfx_mode", "larecomp.mcla_gpu_metalfx_mode");
  passed &= Check(upscale.mcla_gpu_upscaler.Get() == "off" && upscale.mcla_gpu_metalfx_mode.Get() == "native_aa",
                  "generated settings start from their real defaults before runtime defaults");
  const auto empty_config = std::filesystem::temp_directory_path() /
      ("larecomp-empty-settings-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".toml");
  { std::ofstream output(empty_config, std::ios::binary); }
  passed &= Check(registry.Load(empty_config, rex::SettingLayer::kFile).has_value(),
                  "load an empty settings file before batch defaults");
  GpuSettings gpu;
  const bool gpu_registered = registry.Register(gpu).has_value();
  bool defaults_applied = true;
  const bool batch_exits = larecomp::settings::ApplyStartupDefaults([&](const char* name, const std::string& value) {
    if (std::string_view(name) == "ui.driver" || std::string_view(name) == "apu.driver" ||
        std::string_view(name) == "hid.drivers") return;
    defaults_applied &= registry.SetText(rex::SettingLayer::kTitle, name, value).has_value();
  }, BatchMode::kPrecachePipelines, true);
  // Simulate the Apple route even on Windows/Linux: the setting's real value is read from the registry,
  // then the shared startup-copy function receives the availability Apple reports for MetalFX.
  const bool actual_choice = upscale.mcla_gpu_upscaler.Get() == "metalfx";
  passed &= Check(gpu_registered && defaults_applied && batch_exits &&
                      gpu.driver.Get() == "none" && upscale.mcla_gpu_upscaler.Get() == "metalfx" && actual_choice &&
                      mcla::gpu::PipelineStartupSamples(2, actual_choice) == std::vector<uint32_t>{2, 1} &&
                      upscale.mcla_gpu_metalfx_mode.Get() == "native_aa",
                  "batch prebuild uses the real setting default and prepares the Mac startup copies");
  passed &= Check(upscale.mcla_gpu_frame_generation.Get() == "off",
                  "a fresh settings file leaves frame generation off");
  std::filesystem::remove(empty_config);
  passed &= Check(upscale.mcla_gpu_upscaler.Get() == "metalfx" &&
                      upscale.mcla_gpu_metalfx_mode.Get() == "native_aa",
                  "batch mode applies only the startup upscaler default; other settings keep their generated defaults");
  defaults_applied = true;
  const bool interactive_returns = larecomp::settings::ApplyStartupDefaults(
      [&](const char* name, const std::string& value) {
        defaults_applied &= registry.SetText(rex::SettingLayer::kTitle, name, value).has_value();
      },
      BatchMode::kNone, true);
  passed &= Check(!interactive_returns && defaults_applied &&
                      upscale.mcla_gpu_upscaler.Get() == "metalfx" &&
                      upscale.mcla_gpu_metalfx_mode.Get() == "quality",
                  "interactive Mac defaults read back as MetalFX Quality from the settings registry");
  const auto apple_config = std::filesystem::path(__FILE__).parent_path() / "testdata" / "runtime" / "apple.toml";
  passed &= Check(gpu_registered && registry.Load(apple_config, rex::SettingLayer::kFile).has_value() &&
                      upscale.mcla_gpu_upscaler.Get() == "off" && upscale.mcla_gpu_metalfx_mode.Get() == "native_aa",
                  "a saved choice overrides the batch prebuild's real defaults");
  defaults_applied = true;
  const bool saved_interactive_returns = larecomp::settings::ApplyStartupDefaults(
      [&](const char* name, const std::string& value) {
        defaults_applied &= registry.SetText(rex::SettingLayer::kTitle, name, value).has_value();
      },
      BatchMode::kNone, true);
  passed &= Check(!saved_interactive_returns && defaults_applied &&
                      upscale.mcla_gpu_upscaler.Get() == "off" &&
                      upscale.mcla_gpu_metalfx_mode.Get() == "native_aa",
                  "the interactive Mac defaults keep a saved upscaler and mode");
  defaults_applied = true;
  const bool saved_batch_exits = larecomp::settings::ApplyStartupDefaults([&](const char* name, const std::string& value) {
    if (std::string_view(name) == "ui.driver" || std::string_view(name) == "apu.driver" ||
        std::string_view(name) == "hid.drivers") return;
    defaults_applied &= registry.SetText(rex::SettingLayer::kTitle, name, value).has_value();
  }, BatchMode::kPrecachePipelines, true);
  passed &= Check(saved_batch_exits && defaults_applied && gpu.driver.Get() == "none" &&
                      upscale.mcla_gpu_upscaler.Get() == "off" &&
                      mcla::gpu::PipelineStartupSamples(2, false) == std::vector<uint32_t>{2},
                  "batch mode keeps a saved off choice and prepares only its startup samples");
  if (gpu_registered) registry.Unregister(gpu);
  registry.Unregister(upscale);
  const auto config = std::filesystem::path(__FILE__).parent_path() / "testdata" / "runtime" / "larecomp.toml";
  const auto loaded = registry.Load(config, rex::SettingLayer::kFile);
  passed &= Check(loaded && runtime.title_memory_mb.Get() == 496 &&
                      runtime.title_memory_mb.GetLayer() == rex::SettingLayer::kFile,
                  "larecomp.toml can set another cap");
  registry.Unregister(runtime);
  return passed ? 0 : 1;
}

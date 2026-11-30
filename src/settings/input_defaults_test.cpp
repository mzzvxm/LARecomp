#include "settings/input_defaults.h"

#include <cstdio>
#include <filesystem>

#include <rex/setting.h>
#include <rex/settings_registry.h>

namespace {

// The SDK loads its input module dynamically. Use its setting name, type and default in the real registry.
class InputSettings final : public rex::SettingOwner {
 public:
  InputSettings() : SettingOwner("hid") {}
  REX_SETTING(bool, shared_pads, false, "Every pad feeds user 0", rex::kInitOnly);
  REX_SETTING(bool, mnk_mode, false, "Keyboard and mouse act as a pad");
  REX_SETTING(bool, mnk_mouse, false, "The mouse moves the right stick");
};

bool Check(bool condition, const char* description) {
  std::printf("%s %s\n", condition ? "PASS" : "FAIL", description);
  return condition;
}

}  // namespace

int main() {
  auto& registry = rex::GetSettingsRegistry();
  InputSettings input;
  if (!Check(registry.Register(input).has_value(), "register input settings")) return 1;

  bool applied = true;
  larecomp::settings::ApplyInputDefaults([&](const char* name, const char* value) {
    applied &= registry.SetText(rex::SettingLayer::kTitle, name, value).has_value();
  });
  bool passed = Check(applied && input.shared_pads.Get() && input.shared_pads.GetLayer() == rex::SettingLayer::kTitle,
                      "the game enables shared pads by default");
  const auto config = std::filesystem::path(__FILE__).parent_path() / "testdata" / "input" / "larecomp.toml";
  const auto loaded = registry.Load(config, rex::SettingLayer::kFile);
  passed &= Check(loaded && !input.shared_pads.Get() && input.shared_pads.GetLayer() == rex::SettingLayer::kFile,
                  "larecomp.toml can turn shared pads off");
  registry.Unregister(input);
  return passed ? 0 : 1;
}

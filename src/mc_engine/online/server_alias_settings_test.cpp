// The online client's server setting follows the official server's address at whatever layer it has, with the
// real settings registry, and nothing becomes a change that a save writes. No network: the look-up is made up.
//   cmake --build <build dir> --target larecomp_server_alias_settings_test, then run it (exit 0 = passed).
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <rex/setting.h>
#include <rex/settings_registry.h>

#include "mc_engine/core/config_save.h"
#include "server_alias_game.h"
#include "settings/larecomp_settings.h"

namespace alias = larecomp::server_alias;
namespace cv = larecomp::cvar;

namespace {

// The SDK's setting, which only the running game registers.
class Online final : public rex::SettingOwner {
 public:
  REX_SETTING(std::string, server, "127.0.0.1", "Relay address.");
  Online() : SettingOwner("mcla_online") {}
};

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) std::printf("FAIL: %s\n", what), ++g_failed;
}

bool Becomes(const std::string& value) {
  for (int i = 0; i < 500; ++i) {
    if (cv::GetFlagByName("mcla_online_server") == value) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

// A saved configuration at `layer`, then a start at which the name answers another address.
void Moved(Online& online, rex::SettingLayer layer, const char* configured, const char* what) {
  std::printf("%s\n", what);
  alias::SetPairForTests(alias::kName, alias::kBuiltInAddress);
  (void)online.server.Reset();
  Check(static_cast<bool>(online.server.SetText(layer, configured)), "the value is set");
  alias::StartForGame([](const std::string&) { return std::vector<std::string>{"203.0.113.9"}; });
  Check(Becomes("203.0.113.9:443"), "the setting follows the server");
  Check(online.server.Get() == "203.0.113.9:443", "the online client reads the new address");
  Check(online.server.GetLayer() == layer, "the layer stays");

  const auto file = std::filesystem::temp_directory_path() / "larecomp_server_alias_settings_test.toml";
  std::filesystem::remove(file);
  Check(larecomp::SaveCvarsToConfig(file), "save");
  std::ifstream in(file);
  const std::string saved{std::istreambuf_iterator<char>(in), {}};
  Check(saved.find("server") == std::string::npos && saved.find("203.0.113") == std::string::npos,
        "a save writes nothing of it");
  in.close();
  std::filesystem::remove(file);
}

}  // namespace

int main() {
  static Online online;
  auto& registry = rex::GetSettingsRegistry();
  if (!larecomp::settings::RegisterAll(registry) || !registry.Register(online)) return 2;
  registry.AddAlias("mcla_online_server", online.server.GetName());

  // In the order of the layers: the startup default (nothing saved), larecomp.toml, the command line.
  Moved(online, rex::SettingLayer::kTitle, "62.83.162.74:443", "startup default");
  Moved(online, rex::SettingLayer::kFile, "play.larecomp.com:443", "larecomp.toml");
  Moved(online, rex::SettingLayer::kCommandLine, "62.83.162.74:443", "command line");

  // The player's own pick is saved by name.
  Check(cv::SetFlagByName("mcla_online_server", "play.larecomp.com:443"), "pick the server");
  Check(Becomes("203.0.113.9:443"), "a pick is given to the client as a number");
  const auto value = larecomp::CvarTomlValue("mcla_online_server", cv::GetFlagByName("mcla_online_server"));
  Check(value && value->find("play.larecomp.com:443") != std::string::npos, "and written by name");

  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}

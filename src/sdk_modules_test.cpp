#include "mc_engine/music/audio_output.h"
#include "native_gfx/nocp/guest_gpu.h"
#include "native_gfx/nocp/nocp_driver.h"
#include "settings_ui/catalog_app_info.h"

#include <cstdio>
#include <string_view>

namespace mcla::native_gfx::nocp {
bool Install(rex::IGuestInterrupts&, const rex::VideoMode&) { return true; }
void Shutdown() {}
uint32_t ReadGuestRegister(uint32_t) { return 0; }
void WriteGuestRegister(uint32_t, uint32_t) {}
}  // namespace mcla::native_gfx::nocp

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (false)

class EmptyFactory : public rex::IInterfaceFactory {
 public:
  rex::IInterface* Find(std::string_view, rex::u32) override { return nullptr; }
  std::vector<rex::IInterface*> FindAll(std::string_view, rex::u32) override { return {}; }
};

template <typename Interface>
Interface* CheckModule(rex::IModule& module, std::string_view name) {
  CHECK(module.GetName() == name);
  const auto served = module.GetServedInterfaces();
  CHECK(served.size() == 1);
  if (!served.empty()) {
    CHECK(std::string_view(served[0].name) == Interface::kInterface.name);
    CHECK(served[0].version == Interface::kInterface.version);
  }
  CHECK(module.GetNeeds().required.empty());
  CHECK(module.QueryInterface(Interface::kInterface.name, Interface::kInterface.version + 1) == nullptr);
  auto* found = module.QueryInterface(Interface::kInterface.name, Interface::kInterface.version);
  CHECK(found != nullptr);
  return static_cast<Interface*>(found);
}
}  // namespace

int main() {
  auto& audio = mcla::audio::Module();
  auto* audio_drivers = CheckModule<rex::IDriverModule>(audio, "larecomp-audio");
  if (audio_drivers) {
    auto drivers = audio_drivers->GetDrivers();
    CHECK(drivers.size() == 1);
    if (!drivers.empty()) CHECK(drivers[0].name == "larecomp");
  }
  EmptyFactory factory;
  CHECK(mcla::audio::detail::Factory() == nullptr);
  CHECK(audio.Connect(factory));
  CHECK(mcla::audio::detail::Factory() == &factory);
  audio.Disconnect();
  CHECK(mcla::audio::detail::Factory() == nullptr);

  auto& graphics = mcla::native_gfx::nocp::Module();
  auto* graphics_drivers = CheckModule<rex::IDriverModule>(graphics, "larecomp-nocp");
  if (graphics_drivers) {
    auto drivers = graphics_drivers->GetDrivers();
    CHECK(drivers.size() == 1);
    if (!drivers.empty()) CHECK(drivers[0].name == "larecomp");
  }
  larecomp::settings_ui::CatalogAppInfo catalog;
  auto* app = CheckModule<rex::IAppInfo>(catalog, "settings-ui");
  if (app) CHECK(app->GetAppName() == "larecomp");
  std::printf("%s: game SDK modules\n", failures ? "FAIL" : "PASS");
  return failures ? 1 : 0;
}

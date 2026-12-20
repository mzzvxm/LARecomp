// Exercise the request builders used by the city-pack entry points.
#include "larecomp_city_pack.cpp"

#include <cstdio>
#include <cstdlib>
#include <rex/settings_registry.h>

namespace larecomp {
const char* const kBuildId = "test";
const char* const kBuildCommit = "test";
}  // namespace larecomp

namespace mc::modloader {
bool LzxDecompress(const uint8_t*, size_t, std::vector<uint8_t>&, size_t) { return false; }
}  // namespace mc::modloader

int main() {
  namespace city = larecomp::citypackbuild;
  auto& registry = rex::GetSettingsRegistry();
  if (!larecomp::settings::RegisterAll(registry)) return 1;
#ifdef _WIN32
  _putenv_s(mcla::gpu::gbuffer::kTextureTableEnvironment, "invented-materials.txt");
#else
  setenv(mcla::gpu::gbuffer::kTextureTableEnvironment, "invented-materials.txt", 1);
#endif
  const auto before = city::MakeRequest("game", "shader/city");
  const auto before_hit = city::MakeHitRequest(before);
  if (before.mods_rpf.empty() || before_hit.texture_rows.size() != 3) {
    std::fprintf(stderr, "normal city requests must include mod sources\n");
    return 1;
  }
  if (!registry.SetText(rex::SettingLayer::kCommandLine, "larecomp.play_without_mods", "true")) return 1;
  const auto after = city::MakeRequest("game", "shader/city");
  const auto after_hit = city::MakeHitRequest(after);
  if (!after.mods_rpf.empty() || after_hit.texture_rows.size() != 1) {
    std::fprintf(stderr, "clean city requests must omit mod sources\n");
    return 1;
  }
  return 0;
}

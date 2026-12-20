#include "archive_build.h"
#include "settings/larecomp_settings.h"

#include <cstdio>
#include <rex/settings_registry.h>

namespace {
int resets = 0;
int builds = 0;
}

namespace mc::modloader::archive_build {
void Reset() { ++resets; }
void BuildEnabled() { ++builds; }
}  // namespace mc::modloader::archive_build

int main() {
    auto& registry = rex::GetSettingsRegistry();
    if (!larecomp::settings::RegisterAll(registry)) return 1;
    mc::modloader::BuildModArchives();
    const bool set = registry.SetText(rex::SettingLayer::kCommandLine,
                                       "larecomp.play_without_mods", "true").has_value();
    mc::modloader::BuildModArchives();
    if (!set || resets != 2 || builds != 1) {
        std::fprintf(stderr, "archive construction must be skipped only for a clean session\n");
        return 1;
    }
    return 0;
}

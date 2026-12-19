#pragma once

#include "camera_bindings.h"

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace larecomp::camera_bindings {

enum class MigrationResult { NotNeeded, SessionOnly, Saved, SaveFailed };

template <typename StringSetting, typename Name, typename Text>
std::vector<std::pair<std::string, std::string>> migration_values(
    const std::array<StringSetting*, 5>& keys, const std::array<StringSetting*, 5>& views,
    Name name, Text text) {
    std::vector<std::pair<std::string, std::string>> result;
    for (size_t i = 0; i < keys.size(); ++i) {
        result.emplace_back(name(*keys[i]), text(*keys[i]));
        result.emplace_back(name(*views[i]), text(*views[i]));
    }
    result.emplace_back("kb_drive_camera_migrated", "true");
    return result;
}

// Run after file and command-line settings have been loaded. A caller-owned
// guard makes repeated startup and input-poll calls harmless.
template <typename StringSetting, typename BoolSetting, typename Layer, typename Parse, typename Save>
MigrationResult migrate_startup(bool& attempted, StringSetting& old_keys, StringSetting& old_views,
                                BoolSetting& migrated, const std::array<StringSetting*, 5>& keys,
                                const std::array<StringSetting*, 5>& views, Layer file, Layer runtime,
                                Parse parse, Save save) {
    if (attempted) return MigrationResult::NotNeeded;
    attempted = true;
    if (migrated.Get()) return MigrationResult::NotNeeded;
    const auto key_layer = old_keys.GetLayer();
    const auto view_layer = old_views.GetLayer();
    if (key_layer < file && view_layer < file) return MigrationResult::NotNeeded;

    const auto positions = parse(old_keys.Get(), old_views.Get());
    bool can_save = key_layer <= file && view_layer <= file;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i]->GetLayer() > file || views[i]->GetLayer() > file) can_save = false;
        if (keys[i]->GetLayer() < file && !keys[i]->Set(runtime, positions[i].keys)) can_save = false;
        if (views[i]->GetLayer() < file &&
            !views[i]->Set(runtime, positions[i].view ? std::to_string(*positions[i].view) : "")) can_save = false;
    }
    if (!can_save) return MigrationResult::SessionOnly;
    if (!save(keys, views)) return MigrationResult::SaveFailed;
    (void)migrated.Set(runtime, true);
    return MigrationResult::Saved;
}

} // namespace larecomp::camera_bindings

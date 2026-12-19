#include "camera_startup_migration.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

using namespace larecomp::camera_bindings;
namespace camera_startup_test {

enum class Layer { Default, File, CommandLine, Runtime };
template <typename T> struct Setting {
    T value{};
    Layer layer = Layer::Default;
    bool accept = true;
    std::string name;
    T Get() const { return value; }
    Layer GetLayer() const { return layer; }
    bool Set(Layer next, T v) { if (!accept) return false; layer = next; value = std::move(v); return true; }
};

inline void run() {
    Setting<std::string> old_keys, old_views;
    Setting<bool> migrated;
    std::array<Setting<std::string>, 5> key_storage{}, view_storage{};
    std::array<Setting<std::string>*, 5> keys{}, views{};
    for (size_t i = 0; i < keys.size(); ++i) {
        keys[i] = &key_storage[i]; views[i] = &view_storage[i];
        keys[i]->name = "kb_drive_camera_" + std::to_string(i + 1) + "_keys";
        views[i]->name = "kb_drive_camera_" + std::to_string(i + 1) + "_view";
    }
    bool attempted = false, save_ok = true;
    int saves = 0, parses = 0;
    std::vector<std::pair<std::string, std::string>> written;
    const auto parse = [&](const std::string& key_text, const std::string& view_text) {
        ++parses;
        CHECK(key_text == "2,1" && view_text == "0,4");
        return migrate({"2", "1"}, {0, 4});
    };
    const auto save = [&](const auto& saved_keys, const auto& saved_views) {
        ++saves;
        written = migration_values(saved_keys, saved_views,
            [](const auto& setting) { return setting.name; },
            [](const auto& setting) { return setting.Get(); });
        return save_ok;
    };

    // The caller's startup ordering is not exercised by this host test.
    old_keys.value = "2,1"; old_keys.layer = Layer::File;
    old_views.value = "0,4"; old_views.layer = Layer::File;
    key_storage[1].value = "PlayerKey"; key_storage[1].layer = Layer::File;
    CHECK(migrate_startup(attempted, old_keys, old_views, migrated, keys, views,
                          Layer::File, Layer::Runtime, parse, save) == MigrationResult::Saved);
    CHECK(migrated.Get() && saves == 1);
    CHECK(key_storage[0].Get() == "2" && view_storage[0].Get() == "0");
    CHECK(key_storage[1].Get() == "PlayerKey" && view_storage[1].Get() == "4");
    CHECK(written.size() == 11);
    for (size_t i = 0; i < 5; ++i) {
        CHECK(written[2 * i].first == keys[i]->name);
        CHECK(written[2 * i + 1].first == views[i]->name);
    }
    CHECK(written[10] == std::make_pair(std::string("kb_drive_camera_migrated"), std::string("true")));
    CHECK(migrate_startup(attempted, old_keys, old_views, migrated, keys, views,
                          Layer::File, Layer::Runtime, parse, save) == MigrationResult::NotNeeded);
    CHECK(saves == 1);

    // A command-line override is usable for this session but must not be saved.
    attempted = false;
    migrated = {};
    old_keys.layer = Layer::CommandLine;
    CHECK(migrate_startup(attempted, old_keys, old_views, migrated, keys, views,
                          Layer::File, Layer::Runtime, parse, save) == MigrationResult::SessionOnly);
    CHECK(saves == 1 && !migrated.Get());

    // A failure must not retry parsing or saving on later input polls.
    old_keys.layer = Layer::File;
    for (size_t i = 0; i < keys.size(); ++i) {
        keys[i]->layer = Layer::Default; views[i]->layer = Layer::Default;
    }
    key_storage[1].layer = Layer::File;
    attempted = false; save_ok = false;
    CHECK(migrate_startup(attempted, old_keys, old_views, migrated, keys, views,
                          Layer::File, Layer::Runtime, parse, save) == MigrationResult::SaveFailed);
    const int failed_saves = saves, failed_parses = parses;
    CHECK(migrate_startup(attempted, old_keys, old_views, migrated, keys, views,
                          Layer::File, Layer::Runtime, parse, save) == MigrationResult::NotNeeded);
    CHECK(saves == failed_saves && parses == failed_parses);

    attempted = false; save_ok = true;
    for (size_t i = 0; i < keys.size(); ++i) {
        keys[i]->layer = Layer::Default; views[i]->layer = Layer::Default;
    }
    key_storage[0].accept = false;
    CHECK(migrate_startup(attempted, old_keys, old_views, migrated, keys, views,
                          Layer::File, Layer::Runtime, parse, save) == MigrationResult::SessionOnly);
    const int refused_parses = parses;
    CHECK(migrate_startup(attempted, old_keys, old_views, migrated, keys, views,
                          Layer::File, Layer::Runtime, parse, save) == MigrationResult::NotNeeded);
    CHECK(saves == failed_saves && parses == refused_parses);

    attempted = false; key_storage[0].accept = true;
    for (size_t i = 0; i < keys.size(); ++i) {
        keys[i]->layer = Layer::Default; views[i]->layer = Layer::Default;
    }
    key_storage[0].value = "CommandKey"; key_storage[0].layer = Layer::CommandLine;
    CHECK(migrate_startup(attempted, old_keys, old_views, migrated, keys, views,
                          Layer::File, Layer::Runtime, parse, save) == MigrationResult::SessionOnly);
    CHECK(key_storage[0].Get() == "CommandKey" && saves == failed_saves);
}

} // namespace camera_startup_test

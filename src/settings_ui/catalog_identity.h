#pragma once

#include "../../documentation/contract/cpp/mini_json.h"
#include "keyboard_availability.h"
#include "catalog_file_lock.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <chrono>
#include <string>
#include <string_view>
#include <thread>

namespace larecomp::settings_ui {

struct CatalogIdentity {
    std::string_view game_version;
    std::string_view commit;
    std::string_view exe_id;
};

inline bool CatalogMatchesBuild(std::string_view bytes, const CatalogIdentity& expected) {
    minijson::Json doc;
    if (!minijson::Parse(bytes, &doc)) return false;

    const auto matches = [](const minijson::Json* field, std::string_view value) {
        return field && field->IsString() && field->s == value;
    };
    const auto is_v1 = [](const minijson::Json* field) {
        return field && field->IsNumber() && field->n == 1;
    };
    const auto* settings = doc.Find("settings");
    const auto* tabs = doc.Find("tabs");
    if (!matches(doc.Find("schema"), "larecomp.settings-ui") ||
        !is_v1(doc.Find("schema_version")) || !is_v1(doc.Find("min_reader")) ||
        !is_v1(doc.Find("expr_version")) || !settings || !settings->IsObject() ||
        !tabs || !tabs->IsArray()) {
        return false;
    }

    const auto* generated = doc.Find("generated");
    if (!generated || !generated->IsObject() ||
        !matches(generated->Find("game_version"), expected.game_version) ||
        !matches(generated->Find("exe_id"), expected.exe_id)) {
        return false;
    }

    // The exporter omits commit when the build has none.
    const auto* commit = generated->Find("commit");
    return expected.commit.empty() ? commit == nullptr : matches(commit, expected.commit);
}

inline bool RefreshCatalogIfStale(const std::filesystem::path& path, const CatalogIdentity& identity,
                                  const auto& write_catalog) {
    if (std::ifstream file(path, std::ios::binary); file) {
        const std::string bytes(std::istreambuf_iterator<char>(file), {});
        if (CatalogMatchesBuild(bytes, identity)) return false;
    }
    write_catalog();
    return true;
}

// Runtime availability belongs to one game process, not to the executable.
// An accepted catalog is made unknown again before this run can publish it.
// If the lock or atomic replacement fails, the last run's known snapshot may
// remain; never truncate or remove the catalog as a fallback.
inline bool RefreshCatalogAtStartup(const std::filesystem::path& path, const CatalogIdentity& identity,
                                    const auto& write_catalog, const auto& write_bytes) {
    if (std::ifstream file(path, std::ios::binary); file) {
        const std::string bytes(std::istreambuf_iterator<char>(file), {});
        file.close();
        if (CatalogMatchesBuild(bytes, identity)) {
            const auto cleared = PatchKeyboardAvailability(bytes, {}, {}, {}, false);
            if (cleared) {
                if (*cleared != bytes) write_bytes(*cleared);
                return false;
            }
        }
    }
    write_catalog();
    return true;
}

// This is the startup entry point used by the game. When available, the lock
// covers identity and the reset of the preceding run's snapshot.
inline bool RefreshCatalogForGame(const std::filesystem::path& path, std::string_view version,
                                  std::string_view commit, const auto& get_exe_id,
                                  const auto& write_catalog, const auto& write_bytes) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        CatalogFileLock lock(path);
        if (lock.busy()) {
            if (std::chrono::steady_clock::now() >= deadline)
                throw std::runtime_error("the settings catalog is busy");
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }
        const auto exe_id = get_exe_id();
        const CatalogIdentity identity{version, commit, exe_id};
        return RefreshCatalogAtStartup(path, identity, [&] { write_catalog(identity); }, write_bytes);
    }
}

}  // namespace larecomp::settings_ui

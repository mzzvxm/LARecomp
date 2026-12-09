#pragma once

#include "../../documentation/contract/cpp/mini_json.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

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

}  // namespace larecomp::settings_ui

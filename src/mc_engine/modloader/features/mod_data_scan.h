#pragma once

#include "mc_engine/modloader/mod_session.h"
#include "mc_engine/modloader/modloader.h"
#include "mod_data.h"

#include <algorithm>
#include <system_error>

namespace mc::modloader {

inline std::vector<std::filesystem::path> ModDataFolders(const std::filesystem::path& root) {
    std::vector<std::filesystem::path> mods;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
        if (entry.is_directory(ec) && !IsReservedModFolder(entry.path().filename().string()))
            mods.push_back(entry.path());
    }
    std::sort(mods.begin(), mods.end());
    return mods;
}

inline std::vector<ModDataFile> ScanModDataFiles(const std::filesystem::path& root, const char* name,
                                                 bool without_mods) {
    std::vector<ModDataFile> out;
    if (!larecomp::mods::Enabled(larecomp::mods::Route::kModData, without_mods)) return out;
    const auto mods = ModDataFolders(root);
    std::error_code ec;
    for (size_t i = 0; i < mods.size(); ++i) {
        const std::filesystem::path file = mods[i] / name;
        if (std::filesystem::is_regular_file(file, ec))
            out.push_back({int(i), mods[i].filename().string(), file});
    }
    return out;
}

inline std::vector<ModDataFile> ScanModDataFolderFiles(const std::filesystem::path& root, const char* folder,
                                                       const char* extension, bool without_mods) {
    std::vector<ModDataFile> out;
    if (!larecomp::mods::Enabled(larecomp::mods::Route::kModData, without_mods)) return out;
    const auto mods = ModDataFolders(root);
    std::error_code ec;
    for (size_t i = 0; i < mods.size(); ++i) {
        const auto dir = FindDirNoCase(mods[i], folder);
        if (!std::filesystem::is_directory(dir, ec)) continue;
        std::vector<std::filesystem::path> files;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (entry.is_regular_file(ec) && EqualsNoCase(entry.path().extension().string(), extension))
                files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        for (auto& file : files) out.push_back({int(i), mods[i].filename().string(), file});
    }
    return out;
}

// Index data sources before their consumers run, so a startup failure can still
// identify the installed mod. The normal readers validate the contents later.
template <typename Accept>
void AcceptPresentModData(const std::filesystem::path& root, bool without_mods, Accept accept) {
    for (const char* name : {"warps.txt", "glows.bin", "lights.bin", "breakables.bin", "music_titles.txt"})
        for (const auto& file : ScanModDataFiles(root, name, without_mods)) accept(file.mod_name);
    for (const auto& file : ScanModDataFolderFiles(root, "rigs", ".toml", without_mods)) accept(file.mod_name);
}

}  // namespace mc::modloader

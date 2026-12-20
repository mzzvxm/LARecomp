#pragma once

#include "mc_engine/modloader/mod_paths.h"

#include <filesystem>
#include <vector>

namespace mc::music {

// Check the same folders and file type the music builder scans, without
// reading or writing any of the tracks or their metadata.
inline bool HasMusicFiles(const std::vector<std::filesystem::path>& folders) {
    for (const auto& folder : folders) {
        std::error_code ec;
        for (const auto& file : std::filesystem::directory_iterator(folder, ec)) {
            if (ec) break;
            if (file.is_regular_file(ec) &&
                mc::modloader::EqualsNoCase(file.path().extension().string(), ".mp3")) return true;
        }
    }
    return false;
}

}  // namespace mc::music

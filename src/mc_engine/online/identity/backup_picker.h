#pragma once

#include "os/file_pick.h"

namespace larecomp::identity {

// The same field names a new export or an existing backup to import.
template <class Config, class UI>
os::FilePick PickBackupFile(UI& ui, const std::filesystem::path& start) {
    Config config;
    config.mode = Config::Mode::kSaveFile;
    config.title = "Identity backup file";
    config.default_location = start;
    config.filters = {{"LARecomp identity backup (*.lrid)", "lrid"}, {"All files", "*"}};
    const auto chosen = ui.ShowFileDialog(config);
    if (!chosen) return os::FromDialogAnswer(false, {}, chosen.error().message);
    auto pick = os::FromDialogAnswer(true, *chosen, "");
    // An existing backup selected for import must keep its exact name.
    std::error_code ec;
    if (!pick.path.empty() && !pick.path.has_extension() && !std::filesystem::exists(pick.path, ec) && !ec)
        pick.path += ".lrid";
    return pick;
}

}  // namespace larecomp::identity

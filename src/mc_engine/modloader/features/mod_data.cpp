#include "mod_data.h"
#include "mod_data_scan.h"
#include "mc_engine/modloader/mod_session_setting.h"

#include "mc_engine/modloader/modloader.h"
#include "settings/larecomp_settings.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <rex/platform/file.h>
#endif

#include <system_error>

namespace {

std::filesystem::path ModelsDir() {
    std::error_code ec;
#if defined(_WIN32)
    wchar_t exe[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH))
        return mc::modloader::ModRootDir(std::filesystem::path(exe).parent_path());
#else
    // The folder of the executable (the mods sit beside the program), not the current directory.
    if (const std::filesystem::path folder = rex::platform::GetExecutableFolder(); !folder.empty())
        return mc::modloader::ModRootDir(folder);
#endif
    return mc::modloader::ModRootDir(std::filesystem::current_path(ec));
}

}  // namespace

std::vector<ModDataFile> FindModDataFiles(const char* name) {
    return mc::modloader::ScanModDataFiles(ModelsDir(), name, larecomp::mods::WithoutMods());
}

std::vector<ModDataFile> FindModDataFolderFiles(const char* folder, const char* extension) {
    return mc::modloader::ScanModDataFolderFiles(ModelsDir(), folder, extension,
                                                 larecomp::mods::WithoutMods());
}

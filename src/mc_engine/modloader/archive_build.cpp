#include "archive_build.h"
#include "mod_session_setting.h"

namespace mc::modloader {

void BuildModArchives() {
    archive_build::Reset();
    if (!larecomp::mods::Enabled(larecomp::mods::Route::kArchive,
                                  larecomp::mods::WithoutMods())) return;
    archive_build::BuildEnabled();
}

}  // namespace mc::modloader

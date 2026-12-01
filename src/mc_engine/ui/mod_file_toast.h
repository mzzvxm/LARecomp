#pragma once

#include <string>

#include <rex/ui/ui_system.h>

namespace mcla::ui {

// The pop-up for the mod files the modloader refused: one MCLA panel per mod with
// each file and what is wrong with it, on screen for a few seconds like the
// controller toast, with a bar that runs out with the time.

// Queues one refused file. `archive_path` is the entry the file would have
// replaced and `problem` one short English line. Any thread; may be called before
// StartModFileToasts (the modloader runs during the boot build).
void ReportRefusedModFile(std::string mod, std::string archive_path, std::string problem);

// The same panel for the other thing that goes wrong with a mod: a file that
// could not be read while `item` was being built. The item is not cached, so the
// next start builds it again. Any thread, like the above.
void ReportModReadFailure(std::string mod, std::string item, std::string problem);

// And for a file that would have been refused and was loaded because
// model_mods_load_refused is on. Any thread.
void ReportForcedModFile(std::string mod, std::string archive_path, std::string problem);

// Adds the dialog that shows the queue. A panel's time starts when it is first
// drawn. UI thread; the UI system owns the dialog.
void StartModFileToasts(rex::ui::IUISystem& ui);

}  // namespace mcla::ui

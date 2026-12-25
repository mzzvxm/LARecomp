#include "damaged_file.h"

#include <atomic>
#include <chrono>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <rex/ui/ui_system.h>

#include "damaged_file_core.h"
#include "larecomp_log.h"
#include "mc_engine/modloader/modloader.h"
#include "mc_engine/ui/damaged_file_notice.h"

namespace larecomp::damaged {
namespace {

std::atomic<rex::ui::IUISystem*> g_ui{nullptr};
std::filesystem::path g_game_root;
std::atomic<bool> g_reported{false};

std::string Utf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

void Tell(std::vector<uint8_t> sample) {
    const std::vector<std::string> mods = mc::modloader::ModsWithData(sample);
    std::string names;
    for (const std::string& mod : mods) names += (names.empty() ? "" : ", ") + mod;
    if (!mods.empty()) {
        LARECOMP_APP_ERROR("[damaged] the file the game cannot unpack comes from the mod {}", names);
    }
    if (rex::ui::IUISystem* ui = g_ui.load()) {
        ShowDamagedFileNotice(*ui, mods.empty() ? kTitle : kModTitle, mods.empty() ? std::string(kText) : ModText(mods));
    }
    if (!mods.empty() || sample.empty()) return;
    // Only for the log, after the pop-up is up: the archives are several gigabytes.
    std::error_code ec;
    for (std::filesystem::directory_iterator it(g_game_root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = Utf8(it->path().filename());
        if (it->path().extension() != ".rpf" || name == "xarchive_mods.rpf") continue;
        if (const auto at = FindInFile(it->path(), sample)) {
            LARECOMP_APP_ERROR("[damaged] the data the game cannot unpack is in {}, at byte {}", name, *at);
            return;
        }
    }
    LARECOMP_APP_ERROR("[damaged] the data the game cannot unpack was not found in the game's archives");
}

}  // namespace

void Install(rex::ui::IUISystem& ui, std::filesystem::path game_root) {
    g_game_root = std::move(game_root);
    g_ui.store(&ui);
}

void Report(std::vector<uint8_t> sample) {
    if (g_reported.exchange(true)) return;
    LARECOMP_APP_ERROR("[damaged] the game keeps asking a stream that gives nothing: one of its files cannot be unpacked");
    std::thread(Tell, std::move(sample)).detach();
}

}  // namespace larecomp::damaged

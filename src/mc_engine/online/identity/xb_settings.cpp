#include "xb_live.h"

#include <atomic>

#include "../online_platform.h"
#include "settings/larecomp_settings.h"

namespace larecomp::xb {
namespace {
std::atomic<bool> scores_online{false};
}

bool ScoresOnline() {
    if (kOnlineAvailable) return cvar::GetFlagByName("mcla_online_enable") == "true";
    return Available() && scores_online.load();
}

void SetScoresOnline(bool online) {
    if (!kOnlineAvailable) scores_online.store(online);
}

bool Enabled() {
    return Available() && ScoresOnline() && settings::rmr_server.Get().empty();
}

}  // namespace larecomp::xb

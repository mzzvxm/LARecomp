#include "online_speak_live.h"

#include <chrono>
#include <mutex>
#include <string>
#include <thread>

#include <rex/xam/title_channel.h>

#include "larecomp_log.h"
#include "online_speak.h"
#include "relay_info.h"
#include "settings/immortal.h"
#include "system_link.h"

namespace larecomp::online {
namespace {

using Clock = std::chrono::steady_clock;

// A server that has not told its range by then is taken as one that does not tell it.
constexpr auto kAskFor = std::chrono::milliseconds(1500);
constexpr int kQueryMs = 400;

struct Asking {
    std::mutex mutex;
    std::string server;  // the one being asked, empty when none
    bool answered = false;
    Clock::time_point until{};
};
// The asking thread may outlive the statics.
Asking& TheAsking() {
    static Asking& asking = larecomp::Leak<Asking>();
    return asking;
}
online_version::VersionChoice& Choice() {
    static online_version::VersionChoice& choice = larecomp::Leak<online_version::VersionChoice>();
    return choice;
}

}  // namespace

bool VotesEnabled() { return Choice().VotesEnabled(); }

void ChooseVersion(const std::string& host, uint16_t port, const online_version::Range& range) {
    const std::string server = host + ":" + std::to_string(port);
    const bool chosen = Choice().Take(server, range, SystemLinkSessionUp());
    rex::xam::SetOnlineVersion(Choice().Version());
    if (!chosen) return;
    if (range.known)
        LARECOMP_APP_INFO("[online] version {} for {} (the server takes {} to {})", Choice().Version(), server, range.min,
                          range.max);
    else
        LARECOMP_APP_INFO("[online] version {} for {} (the server does not say what it takes)", Choice().Version(),
                          server);
}

bool ChooseVersion(const std::string& setting) {
    std::string host;
    uint16_t port = 0;
    relay_info::ServerFromSetting(setting, host, port);
    online_version::Range range;
    if (relay_info::LookupCachedRange(host, port, &range)) {
        ChooseVersion(host, port, range);
        return true;
    }
    const std::string server = host + ":" + std::to_string(port);
    Asking& asking = TheAsking();
    std::unique_lock<std::mutex> lock(asking.mutex);
    if (asking.server == server) {
        if (!asking.answered && Clock::now() < asking.until) return false;
        const bool answered = asking.answered;
        asking.server.clear();
        lock.unlock();
        if (!answered) ChooseVersion(host, port, {});
        return true;
    }
    asking.server = server;
    asking.answered = false;
    asking.until = Clock::now() + kAskFor;
    std::thread([host, port, server, &asking] {
        const online_version::Range answer = relay_info::CachedQueryRange(host, port, kQueryMs);
        std::lock_guard<std::mutex> held(asking.mutex);
        if (asking.server != server) return;
        ChooseVersion(host, port, answer);
        asking.answered = true;
    }).detach();
    return false;
}

void ForgetVersion() {
    {
        Asking& asking = TheAsking();
        std::lock_guard<std::mutex> lock(asking.mutex);
        asking.server.clear();
    }
    Choice().Forget();
}

void StartVersion() { rex::xam::SetOnlineVersion(Choice().Version()); }

}  // namespace larecomp::online

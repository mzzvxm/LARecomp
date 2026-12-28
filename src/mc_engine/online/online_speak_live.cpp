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
#include "vote_kick/vote_session.h"

namespace larecomp::online {
namespace {

using Clock = std::chrono::steady_clock;

// A server that has not told its range by then is taken as one that does not tell it.
constexpr auto kAskFor = std::chrono::milliseconds(1500);
constexpr int kQueryMs = 400;

struct Asking {
    std::mutex mutex;
    online_version::VersionLookup lookup;
    std::string host;
    uint16_t port = 0;
    online_version::Range ready;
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
    vote_kick::session.ConnectionChanged();
    if (range.known)
        LARECOMP_APP_INFO("[online] version {} for {} (the server takes {} to {})", Choice().Version(), server, range.min,
                          range.max);
    else
        LARECOMP_APP_INFO("[online] version {} for {} (the server does not say what it takes)", Choice().Version(),
                          server);
}

bool PrepareVersion(const std::string& setting, uint64_t request) {
    Asking& asking = TheAsking();
    std::string host;
    uint16_t port = 0;
    relay_info::ServerFromSetting(setting, host, port);
    const std::string server = host + ":" + std::to_string(port);
    std::lock_guard<std::mutex> lock(asking.mutex);
    auto& lookup = asking.lookup;
    online_version::Range range;
    if (!relay_info::LookupCachedRange(host, port, &range)) {
        if (lookup.server != server || lookup.request != request) {
            const auto ticket = lookup.Begin(request, server);
            asking.until = Clock::now() + kAskFor;
            std::thread([host, port, ticket, &asking] {
                const auto answer = relay_info::QueryRange(host, port, kQueryMs);
                std::lock_guard<std::mutex> held(asking.mutex);
                asking.lookup.Complete(ticket, answer);
            }).detach();
            return false;
        }
        if (!lookup.answer && Clock::now() < asking.until) return false;
        range = lookup.answer.value_or(online_version::Range{});
    }
    lookup.Begin(0, {});
    asking.host = host;
    asking.port = port;
    asking.ready = range;
    return true;
}

void ApplyVersion() {
    const Asking& asking = TheAsking();
    ChooseVersion(asking.host, asking.port, asking.ready);
}

void ForgetVersion() {
    {
        Asking& asking = TheAsking();
        std::lock_guard<std::mutex> lock(asking.mutex);
        asking.lookup.Begin(0, {});
    }
    Choice().Forget();
    vote_kick::session.ConnectionChanged();
}

void StartVersion() { rex::xam::SetOnlineVersion(Choice().Version()); }

}  // namespace larecomp::online

#include "xb_session.h"
#include "xb_live.h"

#include <atomic>

#include "http.h"
#include "live.h"
#include "log.h"
#include <rex/logging/logger.h>

namespace rexglue_guide::net {
void RefreshRegistration();
}

namespace rexglue_guide::sessions {
bool TryResetSessions();
}

namespace {
std::atomic<bool> open_sign_in{false};
}

namespace rexglue_guide::live {

LiveSnapshot Snapshot(int user) {
    if (user != 0) return {};
    const auto relay = larecomp::xb::CurrentRelay();
    if (!relay.xuid) return {};
    LiveSnapshot snapshot;
    snapshot.signed_in = snapshot.connected = true;
    snapshot.me.xuid = relay.xuid;
    snapshot.me.gamertag = relay.gamertag;
    snapshot.public_ip = relay.public_ip;
    snapshot.token = relay.generation;
    snapshot.server_host = "360.xb.live";
    snapshot.server_port = 443;
    snapshot.server_tls = true;
    snapshot.relay_port = relay.port;
    snapshot.relay_key = relay.key;
    return snapshot;
}

void RequestSignIn() { open_sign_in.store(true); }

}  // namespace rexglue_guide::live

namespace rexglue_guide::http {

Response Request(const Endpoint& endpoint, const std::string& method, const std::string& path,
                 const std::string& body, const std::string& generation,
                 const std::string& content_type, int) {
    if (endpoint.host != "360.xb.live" || !endpoint.tls || endpoint.port != 443 || content_type != "application/json")
        return {.error = "Invalid live360 destination"};
    auto result = larecomp::xb::SessionRequest(generation, method, path, body);
    return {result.status, std::string(result.body.begin(), result.body.end()), result.error};
}

}  // namespace rexglue_guide::http

namespace larecomp::xb {

bool PumpMultiplayer() {
    static const auto categories = rex::GetLogger().AddCategories(rex::log::kGuideLog);
    (void)categories;
    static std::string previous;
    const auto relay = CurrentRelay();
    if (previous != relay.generation) {
        // A publication may still own the session mutex during its HTTP request.
        // Retry on the next frame so signing out never blocks the render thread.
        if (!previous.empty() && !rexglue_guide::sessions::TryResetSessions()) return false;
        if (relay.xuid) rexglue_guide::net::RefreshRegistration();
        previous = relay.generation;
        rexglue_guide::live::NotifySigninChanged();
    }
    return open_sign_in.exchange(false);
}

}  // namespace larecomp::xb

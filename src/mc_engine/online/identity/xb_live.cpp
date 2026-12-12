#include "xb_live.h"
#include "xb_https.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <future>
#include <mutex>
#include <string_view>

#include "mc_engine/cinematic/director/json.h"
#include "settings/immortal.h"
#include "../protocol/identity_protocol.h"

namespace larecomp::xb {

using mc::cinematic::director::Json;
using rmr::net::PostResult;
using Clock = std::chrono::steady_clock;

namespace {

// Only the F8 dialog drives device approval. The two game workers share the resulting session.
struct Link {
    Status status;
    int poll_failures = 0;
    bool write_keys = false;
    std::string poll;
    Clock::time_point next, expires;
    std::chrono::seconds interval{};
    std::future<PostResult> request;
    std::mutex mutex;
    uint64_t xuid = 0;
    std::string token;
};

Link& link = Leak<Link>();

void Clear(std::string message = {}) {
    link.status = {.message = std::move(message)};
    link.poll.clear();
    link.poll_failures = 0;
    link.xuid = 0;
    link.write_keys = false;
    link.token.clear();
}

PostResult SendIfEnabled(std::string_view path, std::string_view body, std::string_view token) {
    if (!Enabled()) return {.error = "xb.live is disabled"};
    return Send(path, body, token);
}

void Receive(const PostResult& result, Clock::time_point now) {
    if (!link.poll.empty()) {
        if (now >= link.expires) return Clear("The code expired. Sign in again to get a new one.");
        const bool transient = result.timed_out || (result.status >= 500 && result.status < 600);
        if (transient && ++link.poll_failures <= 3) {
            link.status.message = "Connection interrupted. Retrying sign-in...";
            link.next = now + link.interval;
            return;
        }
        link.poll_failures = 0;
        link.status.message.clear();
    }
    Json reply;
    std::string error;
    if (!result.transport_ok || result.status != 200 ||
        !Json::Parse(std::string(result.body.begin(), result.body.end()), &reply, &error)) {
        if (result.status == 401) return Clear("Sign-in was not authorized. Check your linked account.");
        if (result.status == 410) return Clear("The code expired or was declined. Try signing in again.");
        if (result.status == 429) return Clear("Too many codes requested. Wait a few minutes and try again.");
        return Clear("Could not sign in to xb.live. Check your connection and linked account.");
    }
    if (link.poll.empty()) {
        const auto& code = reply.Get("code").AsString();
        const auto& poll = reply.Get("poll").AsString();
        const auto ttl = reply.Get("expires_in").AsInt();
        constexpr auto alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        if (code.size() != 9 || code[4] != '-' || code.find_first_not_of(alphabet) != 4 ||
            code.find_first_not_of(alphabet, 5) != std::string::npos ||
            poll.empty() || poll.size() > 64 || ttl <= 0 || ttl > 3600)
            return Clear("Invalid sign-in code from xb.live.");
        link.status.code = code;
        link.poll = poll;
        link.interval = std::chrono::seconds(std::clamp<int64_t>(reply.Get("interval").AsInt(5), 1, 60));
        link.expires = now + std::chrono::seconds(ttl);
    } else {
        const auto& status = reply.Get("status").AsString();
        if (status == "approved") {
            const auto& profile = reply.Get("profile");
            const auto& id = profile.Get("xuid").AsString();
            const auto& tag = profile.Get("gamertag").AsString();
            const auto& token = reply.Get("token").AsString();
            uint64_t xuid = 0;
            const auto parsed = std::from_chars(id.data(), id.data() + id.size(), xuid, 16);
            if (id.size() != 16 || parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size() || !xuid ||
                tag.empty() || tag.size() > 64 || token.size() != 64 ||
                token.find_first_not_of("0123456789abcdef") != std::string::npos)
                return Clear("Invalid xb.live account details.");
            Clear();
            link.status.gamertag = tag;
            link.xuid = xuid;
            link.write_keys = reply.Get("mcla_write_keys").AsBool();
            link.token = token;
            return;
        }
        if (status != "pending") return Clear("Sign-in was declined. Try again.");
    }
    link.next = now + link.interval;
}

}  // namespace

void Start() {
    std::lock_guard lock(link.mutex);
    if (!Enabled() || link.status.pending || link.xuid || link.request.valid()) return;
    Clear();
    link.status.pending = true;
    link.request = std::async(std::launch::async, [] { return SendIfEnabled("/api/link/device/start", "{}", ""); });
}

Status Update(Clock::time_point now) {
    std::lock_guard lock(link.mutex);
    const bool enabled = Enabled();
    if (!enabled) Clear();
    if (link.request.valid() && link.request.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto result = link.request.get();
        if (link.status.pending) Receive(result, now);
    }
    if (enabled && link.status.pending && !link.poll.empty()) {
        if (now >= link.expires) Clear("The code expired. Sign in again to get a new one.");
        else if (!link.request.valid() && now >= link.next) {
            Json request = Json::Object();
            request.Set("poll", link.poll);
            request.Set("mcla_write_keys", true);
            const auto body = request.Dump();
            link.request = std::async(std::launch::async, [body] { return SendIfEnabled("/api/link/device/poll", body, ""); });
        }
    }
    auto status = link.status;
    link.status.session_expired = false;
    if (enabled && !status.pending && link.request.valid()) status.message = "Finishing the previous request...";
    return status;
}

void SignOut() {
    std::lock_guard lock(link.mutex);
    if (link.xuid)
        link.request = std::async(std::launch::async, [token = link.token] { return SendIfEnabled("/api/account/logout", "{}", token); });
    Clear();
}

uint64_t Xuid() {
    std::lock_guard lock(link.mutex);
    return link.xuid;
}

PostResult Post(uint64_t xuid, const char* path, const std::vector<uint8_t>& body, bool score) {
    std::string token, key;
    {
        std::lock_guard lock(link.mutex);
        if (!xuid || xuid != link.xuid) return {.error = "The xb.live account changed"};
        token = link.token;
        if (score && link.write_keys) {
            uint8_t nonce[16];
            identity::RandomBytes(nonce, sizeof(nonce));
            key = identity::ToHex(nonce, sizeof(nonce));
        }
    }
    const auto data = std::string_view(reinterpret_cast<const char*>(body.data()), body.size());
    // A dedicated route also fails closed if the gateway rolls back between attempts.
    const auto route = key.empty() ? std::string("/api/mcla") + path : "/api/mcla/lb/v1/write";
    for (int attempt = 0;; ++attempt) {
        // Re-read the actual settings before every send, including the retry.
        // Online can change between UI ticks or while the first attempt is in flight.
        {
            std::lock_guard lock(link.mutex);
            if (!Enabled()) {
                Clear();
                return {.error = "xb.live is disabled"};
            }
            if (link.token != token) return {.error = "The xb.live account changed"};
        }
        auto result = Send(route, data, token, key);
        std::lock_guard lock(link.mutex);
        if (link.token != token) return {.error = "The xb.live account changed"};
        if (result.status == 401) {
            Clear("Your xb.live session expired. Sign in again.");
            link.status.session_expired = true;
            return result;
        }
        if (attempt || key.empty() || !result.timed_out) return result;
    }
}

}  // namespace larecomp::xb

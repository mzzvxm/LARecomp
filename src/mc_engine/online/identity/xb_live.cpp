#include "xb_live.h"
#include "xb_https.h"
#include "xb_session.h"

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
    uint64_t generation = 0;
    std::future<PostResult> sync;
    uint64_t syncing = 0;
    Clock::time_point next_sync{}, valid_until{};
    Relay relay;
    std::string hosted;
};

Link& link = Leak<Link>();

void Clear(std::string message = {}) {
    link.status = {.message = std::move(message)};
    link.poll.clear();
    link.poll_failures = 0;
    link.xuid = 0;
    link.write_keys = false;
    link.token.clear();
    link.relay = {};
    link.hosted.clear();
    link.next_sync = {};
    link.valid_until = {};
    ++link.generation;
}

void Expired() {
    Clear("Your xb.live session expired. Sign in again.");
    link.status.session_expired = true;
}

// A device approval grants access to the binary MCLA services. Only sync
// authenticates a UDP registration and keeps published rooms discoverable.
void Sync(Clock::time_point now) {
    if (link.sync.valid() && link.sync.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto result = link.sync.get();
        if (link.xuid && link.syncing == link.generation) {
            if (result.status == 401) return Expired();
            Json data;
            std::string error;
            if (result.transport_ok && result.status == 200 &&
                Json::Parse(std::string(result.body.begin(), result.body.end()), &data, &error)) {
                const auto& id = data.Get("me").Get("xuid").AsString();
                const auto& key = data.Get("relay_key").AsString();
                const auto port = data.Get("relay_port").AsInt();
                uint64_t user = 0;
                const auto parsed = std::from_chars(id.data(), id.data() + id.size(), user, 16);
                if (id.size() == 16 && parsed.ec == std::errc{} && parsed.ptr == id.data() + id.size() &&
                    user == link.xuid && port > 0 && port <= 65535 && key.size() == 32 &&
                    key.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
                    link.relay = {user, std::to_string(link.generation), link.status.gamertag,
                                  data.Get("public_ip").AsString(), static_cast<uint16_t>(port), key};
                    link.valid_until = now + std::chrono::seconds(45);
                    link.status.message.clear();
                } else {
                    link.relay = {};
                }
            }
            if (!link.relay.xuid)
                link.status.message = "Multiplayer is unavailable. Retrying the xb.live connection.";
        }
    }
    if (!link.xuid) return;
    if (now >= link.valid_until) link.relay = {};
    link.status.multiplayer = link.relay.xuid != 0;
    if (link.sync.valid() || now < link.next_sync) return;
    link.syncing = link.generation;
    link.next_sync = now + std::chrono::seconds(10);
    link.sync = std::async(std::launch::async, [token = link.token] {
        return SendSession("POST", "/api/sync", R"({"title_id":"545407F8"})", token);
    });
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
    Sync(now);
    auto status = link.status;
    link.status.session_expired = false;
    if (enabled && !status.pending && link.request.valid()) status.message = "Finishing the previous request...";
    return status;
}

void SignOut() {
    std::lock_guard lock(link.mutex);
    if (link.xuid) {
        link.request = std::async(std::launch::async, [token = link.token, host = link.hosted] {
            if (!host.empty()) SendSession("DELETE", "/api/sessions/" + host, "", token);
            return SendIfEnabled("/api/account/logout", "{}", token);
        });
    }
    Clear();
}

Relay CurrentRelay() {
    std::lock_guard lock(link.mutex);
    return link.relay;
}

PostResult SessionRequest(std::string_view generation, std::string_view method, std::string_view path,
                          std::string_view body) {
    std::string token;
    {
        std::lock_guard lock(link.mutex);
        if (generation.empty() || generation != link.relay.generation || !Enabled())
            return {.error = "The multiplayer account changed"};
        token = link.token;
    }
    auto result = SendSession(method, path, body, token);
    std::lock_guard lock(link.mutex);
    if (generation != link.relay.generation) return {.error = "The multiplayer account changed"};
    if (result.status == 401) Expired();
    if (result.transport_ok && result.status == 200) {
        if (method == "POST" && path == "/api/sessions") {
            Json room;
            std::string error;
            if (Json::Parse(std::string(body), &room, &error)) link.hosted = room.Get("id").AsString();
        } else if (method == "DELETE" && path == "/api/sessions/" + link.hosted) {
            link.hosted.clear();
        }
    }
    return result;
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
            Expired();
            return result;
        }
        if (attempt || key.empty() || !result.timed_out) return result;
    }
}

}  // namespace larecomp::xb

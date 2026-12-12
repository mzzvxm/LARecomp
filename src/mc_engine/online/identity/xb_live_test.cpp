// No SDK, network or player credentials. Exercise the F8 flow with the xb.live response formats.
#include "xb_live.h"
#include "xb_https.h"
#include "xb_session.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "../leaderboards/lb_owners.h"
#include "../leaderboards/lb_protocol.h"
#include "../rate_my_ride/rmr_client.h"

namespace {
using namespace std::chrono_literals;
namespace xb = larecomp::xb;
constexpr uint64_t kAlice = 0x0009000000000008ull;
constexpr uint64_t kBob = 0x0009000000000009ull;
std::atomic<int> starts{}, polls{}, posts{}, logouts{};
std::atomic<bool> expired{}, enabled{};
rmr::client::Target current;
constexpr rmr::Token kLocalToken{0x15, 0x22};
int local_token_reads = 0;
std::string start_reply = R"({"code":"ABCD-2345","poll":"handle","interval":1,"expires_in":600})";
std::string poll_reply;
int poll_status = 200;
int failures = 0;
int blocked_attempts = 0;
std::atomic<int> syncs{}, rooms{}, deletes{};
auto now = std::chrono::steady_clock::now();

xb::Status Tick() {
    now += 1s;
    return xb::Update(now);
}

void Check(bool condition, const char* name) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", name);
        std::exit(1);
    }
}

template <class Done>
void Wait(Done done) {
    const auto limit = std::chrono::steady_clock::now() + 6s;
    while (!done(Tick())) {
        Check(std::chrono::steady_clock::now() < limit, "sign-in completed in time");
        std::this_thread::sleep_for(5ms);
    }
}
}  // namespace

namespace rmr::client {
Target ResolveTarget() { return current; }
Token PlayerToken() {
    ++local_token_reads;
    return kLocalToken;
}
}  // namespace rmr::client

namespace larecomp::xb {

bool Enabled() { return enabled; }

rmr::net::PostResult SendSession(std::string_view method, std::string_view path, std::string_view body,
                                 std::string_view token) {
    Check(token == std::string(64, 'c'), "session authorization");
    std::string reply = "{}";
    if (path == "/api/sync") {
        Check(method == "POST" && body == R"({"title_id":"545407F8"})", "MCLA presence");
        const auto call = ++syncs;
        const std::string user = (call == 1 || polls != 2) ? "9" : "8";
        const std::string key(32, call == 2 ? 'x' : 'a');
        reply = R"({"me":{"xuid":"000900000000000)" + user +
                R"("},"relay_port":36120,"relay_key":")" + key + R"(","public_ip":"127.0.0.1"})";
    } else if (method == "DELETE") {
        Check(path == "/api/sessions/8123456789ABCDEF" && body.empty(), "withdraw hosted room");
        ++deletes;
    } else {
        Check(method == "POST" && path == "/api/sessions", "publish room");
        ++rooms;
    }
    return {.transport_ok = true, .status = 200, .body = {reply.begin(), reply.end()}};
}

rmr::net::PostResult Send(std::string_view path, std::string_view body, std::string_view token, std::string_view key) {
    const std::string bearer(64, 'c');
    std::string reply;
    if (path == "/api/link/device/start") {
        Check(token.empty() && body == "{}", "anonymous start");
        ++starts;
        reply = start_reply;
    } else if (path == "/api/link/device/poll") {
        Check(token.empty() && body == R"({"poll":"handle","mcla_write_keys":true})", "private poll handle");
        const int n = ++polls;
        if (failures > 0) {
            --failures;
            if (failures % 2) return {.timed_out = true};
            return {.transport_ok = true, .status = 503};
        }
        if (poll_status != 200) return {.transport_ok = true, .status = poll_status};
        if (!poll_reply.empty()) reply = poll_reply;
        else if (n == 1) reply = R"({"status":"pending"})";
        else {
            const std::string profile = n == 2 ? R"({"xuid":"0009000000000008","gamertag":"Alice"})"
                                                : R"({"xuid":"0009000000000009","gamertag":"Bob"})";
            reply = R"({"status":"approved","mcla_write_keys":)" + std::string(n == 2 ? "false" : "true") + R"(,"token":")" + bearer + R"(","profile":)" + profile + "}";
        }
    } else if (path == "/api/account/logout") {
        Check(token == bearer, "logout only revokes the current token");
        ++logouts;
    } else if (path == "/api/mcla/lb/v1/write") {
        if (body == "stop") {
            ++blocked_attempts;
            enabled = false;  // No UI tick before the worker would retry.
            return {.timed_out = true};
        }
        static std::string previous;
        Check(key.size() == 32 && token == bearer, "keyed write");
        if (previous.empty()) {
            previous = key;
            return {.timed_out = true};
        }
        Check(previous == key, "resend reuses the original key");
        reply.assign(body);
    } else {
        Check(key.empty(), "no write key for reads or older servers");
        if (body == "ride") {
            static int uploads = 0;
            Check(path == "/api/mcla/rmr/v1" && ++uploads == 1, "never replay a ride upload");
            return {.timed_out = true};
        }
        if (body == "old") {
            static int attempts = 0;
            Check(++attempts == 1, "no unprotected retry");
            return {.timed_out = true};
        }
        Check(path == "/api/mcla/lb/v1" || path == "/api/mcla/rmr/v1", "game routes");
        Check(token == bearer && body == std::string_view("a\0b", 3), "binary payload and session");
        ++posts;
        if (expired) return {.transport_ok = true, .status = 401};
        reply.assign(body);
    }
    return {.transport_ok = true, .status = 200, .body = {reply.begin(), reply.end()}};
}
}  // namespace larecomp::xb

int main() {
    using namespace rmr::client;
    const auto choose = [](bool online, std::string server, uint64_t xuid) {
        return ChooseTarget(online, server, "relay:31000", 31002, xuid);
    };
    Check(choose(false, "", kAlice).backend == Backend::kLocal, "offline even when linked");
    Check(choose(false, "custom:81", 0).backend == Backend::kLocal, "no remote connection offline");
    Check(choose(true, "local", kAlice).backend == Backend::kLocal, "forced local");
    const auto custom = choose(true, "custom:81", kAlice);
    Check(custom.host == "custom" && custom.port == 81 && !custom.UsesLinkedAccount(), "community override");
    const auto community = choose(true, "", 0);
    Check(community.backend == Backend::kCommunity && !community.UsesLinkedAccount() &&
          community.host == "relay" && community.port == 31002, "signed out uses relay host, service port");
    Check(ChooseTarget(true, "", "", 0, 0).backend == Backend::kLocal, "no host");
    const auto live = choose(true, "", kAlice);
    Check(live.UsesLinkedAccount() && live.host == "360.xb.live" && live.port == 443, "linked destination");
    Check(live.Attempts(true) == 1 && community.Attempts(true) == 3 && community.Attempts(false) == 1, "no Sum replay");

    Check(live == choose(true, "", kAlice) && live != choose(true, "", kBob) &&
          live != community && community != choose(false, "", 0) &&
          custom != choose(true, "custom:82", 0) && custom != choose(true, "other:81", 0),
          "reject queued requests on account, backend, host or port changes");

    lb::Request score{.op = lb::Op::kWrite};
    rmr::Request ride{.op = rmr::Op::kUpload};
    community.SetRequestToken(score.token);
    choose(false, "", 0).SetRequestToken(ride.token);
    Check(score.token == kLocalToken && ride.token == kLocalToken, "local identity preserved");
    live.SetRequestToken(score.token);
    live.SetRequestToken(ride.token);
    Check(local_token_reads == 2, "linked jobs never read the local secret");
    lb::Request wire_score;
    rmr::Request wire_ride;
    Check(lb::DecodeRequest(lb::EncodeRequest(score), wire_score) && wire_score.token == rmr::Token{},
          "linked score carries no local token");
    Check(rmr::DecodeRequest(rmr::EncodeRequest(ride), wire_ride) && wire_ride.token == rmr::Token{},
          "linked ride carries no local token");

    lb::Owners ids;
    constexpr uint64_t local = 42, owner = 0xfeed000000000009ull;
    constexpr lb::Viewer linked{local, kAlice, true}, relay{local, 22, false};
    Check(ids.XuidForOwner(kAlice, linked) == local, "game recognizes own row");
    Check(ids.OwnerForXuid(local, linked) == kAlice &&
          ids.OwnerForXuid(lb::kLegacyLocalXuid, linked) == kAlice, "local aliases");
    Check(ids.XuidForOwner(owner, relay) == kBob, "community synthetic ID");
    Check(!ids.OwnerForXuid(kBob, linked) && !ids.OwnerForXuid(123, linked), "reject unrecognized IDs");
    Check(ids.XuidForOwner(kBob, linked) == kBob && ids.OwnerForXuid(kBob, linked) == kBob,
          "only linked results establish linked IDs");
    Check(ids.OwnerForXuid(kBob, relay) == owner, "original community owner retained");
    Check(!ids.OwnerForXuid(0, linked), "invalid ID");

    Tick();
    xb::Start();
    enabled = true;
    Tick();
    Check(!starts && !xb::Xuid(), "no sign-in on startup or while offline");
    xb::Start();
    Wait([](auto s) { return s.code == "ABCD-2345"; });
    enabled = false;
    Tick();
    Check(!xb::Xuid() && !polls, "turning online off cancels approval");
    enabled = true;
    xb::Start();
    Wait([](auto s) { return s.gamertag == "Alice"; });
    Wait([](auto s) {
        Check(!s.multiplayer || syncs >= 3, "reject mismatched account and invalid relay key");
        return s.multiplayer;
    });
    const auto alice = xb::CurrentRelay();
    Check(alice.xuid == kAlice && alice.port == 36120 && alice.key == std::string(32, 'a') &&
          alice.public_ip == "127.0.0.1", "authenticated relay details");
    Check(xb::SessionRequest(alice.generation, "POST", "/api/sessions",
                             R"({"id":"8123456789ABCDEF"})").status == 200, "host room");
    const std::vector<uint8_t> data{'a', 0, 'b'};
    for (const auto& changed : {community, custom, choose(false, "", 0), choose(true, "", kBob)}) {
        current = changed;
        Check(Post(live, "/lb/v1", data).error == "Online destination changed" && posts == 0,
              "worker rejects stale destination before sending");
    }
    current = live;
    Check(xb::Xuid() == kAlice && Post(live, "/lb/v1", data).body == data, "linked leaderboard");
    Check(xb::Post(kAlice, "/lb/v1", {'o','l','d'}, true).timed_out, "legacy timeout");
    xb::SignOut();
    Check(!xb::Xuid(), "immediate local logout");
    Wait([](auto s) { return logouts == 1 && s.message.empty(); });
    xb::Start();
    Check(!xb::CurrentRelay().xuid && deletes == 1, "logout clears relay and room");
    Wait([](auto s) { return s.gamertag == "Bob" && s.multiplayer; });
    Check(!xb::SessionRequest(alice.generation, "POST", "/api/sessions", "{}").transport_ok &&
          rooms == 1 && xb::CurrentRelay().xuid == kBob, "isolate sessions across account changes");
    Check(!xb::Post(kAlice, "/lb/v1", data).transport_ok && posts == 1, "stale job never sent");
    Check(xb::Post(kBob, "/rmr/v1", data).body == data, "linked Rate My Ride");
    Check(xb::Post(kBob, "/lb/v1", data, true).body == data, "safe timeout retry");
    Check(xb::Post(kBob, "/rmr/v1", {'r','i','d','e'}).timed_out, "no ride retry on a capable server");
    expired = true;
    Check(xb::Post(kBob, "/lb/v1", data).status == 401 && !xb::Xuid() && posts == 3, "expired session invalidated once");
    Check(!xb::CurrentRelay().xuid, "expiry also disconnects multiplayer");
    const auto notice = Tick();
    Check(notice.session_expired && notice.message.find("expired") != std::string::npos &&
          !Tick().session_expired, "one expiry notice and a persistent F8 message");

    const auto rejected = [](const char* reason) {
        xb::Start();
        Wait([](auto s) { return !s.pending; });
        const auto s = Tick();
        Check(!xb::Xuid() && s.code.empty() && s.message.find(reason) != std::string::npos, reason);
    };
    const auto valid_start = start_reply;
    start_reply = R"({"code":"AB-D-2345","poll":"handle","expires_in":600})";
    rejected("Invalid sign-in code");
    start_reply = R"({"code":"ABCD-2345","poll":"handle","expires_in":3601})";
    rejected("Invalid sign-in code");
    start_reply = R"({"code":"ABCD-2345","poll":"handle","expires_in":0})";
    rejected("Invalid sign-in code");
    start_reply = valid_start;
    poll_reply = R"({"status":"approved","profile":{"xuid":"000900000000000Z","gamertag":"Bob"},"token":")" +
                 std::string(64, 'a') + R"("})";
    rejected("Invalid xb.live account");
    poll_reply = R"({"status":"approved","profile":{"xuid":"0009000000000009","gamertag":"Bob"},"token":")" +
                 std::string(64, 'x') + R"("})";
    rejected("Invalid xb.live account");
    poll_reply.clear();
    poll_status = 401;
    rejected("not authorized");
    poll_status = 410;
    rejected("expired or was declined");
    poll_status = 429;
    rejected("Too many codes");
    poll_status = 200;
    failures = 4;
    rejected("Could not sign in");
    const auto sign_in = [] {
        xb::Start();
        Wait([](auto s) { return s.gamertag == "Bob" && s.message.empty(); });
    };
    failures = 2;
    sign_in();
    enabled = false;
    Check(Tick().gamertag.empty() && !xb::Xuid() && logouts == 1, "offline drops active session locally");
    enabled = true;
    sign_in();
    enabled = false;
    Check(!xb::Post(kBob, "/lb/v1", data).transport_ok && !xb::Xuid() && posts == 3,
          "worker detects offline without a UI tick");
    enabled = true;
    sign_in();
    Check(!xb::Post(kBob, "/lb/v1", {'s','t','o','p'}, true).transport_ok &&
          blocked_attempts == 1 && !xb::Xuid(), "no retry after switching offline");
    std::puts("xb_live_test: all checks passed");
}

// No SDK, network or player credentials. Exercise the F8 flow with the live360 response shapes.
#include "xb_live.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "../leaderboards/lb_owners.h"
#include "../rate_my_ride/rmr_client.h"

namespace {
using namespace std::chrono_literals;
namespace xb = larecomp::xb;
constexpr uint64_t kAlice = 0x0009000000000008ull;
constexpr uint64_t kBob = 0x0009000000000009ull;
std::atomic<int> starts{}, polls{}, posts{}, logouts{};
std::atomic<bool> expired{};

void Check(bool condition, const char* name) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", name);
        std::exit(1);
    }
}

template <class Done>
void Wait(Done done) {
    const auto limit = std::chrono::steady_clock::now() + 6s;
    while (!done(xb::Update(true))) {
        Check(std::chrono::steady_clock::now() < limit, "sign-in completed in time");
        std::this_thread::sleep_for(5ms);
    }
}
}  // namespace

namespace larecomp::xb {

bool Available() { return true; }

rmr::net::PostResult Send(std::string_view path, std::string_view body, std::string_view token, std::string_view key) {
    const std::string bearer(64, 'c');
    std::string reply;
    if (path == "/api/link/device/start") {
        Check(token.empty() && body == "{}", "anonymous start");
        ++starts;
        reply = R"({"code":"ABCD-2345","poll":"handle","interval":1,"expires_in":600})";
    } else if (path == "/api/link/device/poll") {
        Check(token.empty() && body == R"({"poll":"handle","mcla_write_keys":true})", "private poll handle");
        const int n = ++polls;
        if (n == 1) reply = R"({"status":"pending"})";
        else {
            const std::string profile = n == 2 ? R"({"xuid":"0009000000000008","gamertag":"Alice"})"
                                                : R"({"xuid":"0009000000000009","gamertag":"Bob"})";
            reply = R"({"status":"approved","mcla_write_keys":)" + std::string(n == 2 ? "false" : "true") + R"(,"token":")" + bearer + R"(","profile":)" + profile + "}";
        }
    } else if (path == "/api/account/logout") {
        Check(token == bearer, "logout only revokes the current token");
        ++logouts;
    } else if (path == "/api/mcla/lb/v1/write") {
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

    lb::Owners ids;
    constexpr uint64_t local = 42, owner = 0xfeed000000000009ull;
    Check(ids.XuidForOwner(kAlice, local, kAlice, true) == local, "game recognizes own row");
    Check(ids.OwnerForXuid(local, local, kAlice, true) == kAlice &&
          ids.OwnerForXuid(lb::kLegacyLocalXuid, local, kAlice, true) == kAlice, "local aliases");
    Check(ids.XuidForOwner(owner, local, 22, false) == kBob, "community synthetic ID");
    Check(ids.OwnerForXuid(kBob, local, kAlice, true) == kBob &&
          ids.XuidForOwner(kBob, local, kAlice, true) == kBob, "linked IDs ignore synthetic map");
    Check(ids.OwnerForXuid(kBob, local, 22, false) == owner, "original community owner retained");
    Check(ids.OwnerForXuid(0, local, kAlice, true) == 0, "invalid ID");

    xb::Update(false);
    xb::Start();
    xb::Update(true);
    Check(!starts && !xb::Xuid(), "no sign-in on startup or while offline");
    xb::Start();
    Wait([](auto s) { return s.code == "ABCD-2345"; });
    xb::Update(false);
    Check(!xb::Xuid() && !polls, "turning online off cancels approval");
    xb::Update(true);
    xb::Start();
    Wait([](auto s) { return s.gamertag == "Alice"; });
    const std::vector<uint8_t> data{'a', 0, 'b'};
    Check(xb::Xuid() == kAlice && xb::Post(kAlice, "/lb/v1", data).body == data, "linked leaderboard");
    Check(xb::Post(kAlice, "/lb/v1", {'o','l','d'}, true).timed_out, "legacy timeout");
    xb::SignOut();
    Check(!xb::Xuid(), "immediate local logout");
    Wait([](auto s) { return logouts == 1 && s.message.empty(); });
    xb::Start();
    Wait([](auto s) { return s.gamertag == "Bob"; });
    Check(!xb::Post(kAlice, "/lb/v1", data).transport_ok && posts == 1, "stale job never sent");
    Check(xb::Post(kBob, "/rmr/v1", data).body == data, "linked Rate My Ride");
    Check(xb::Post(kBob, "/lb/v1", data, true).body == data, "safe timeout retry");
    Check(xb::Post(kBob, "/rmr/v1", {'r','i','d','e'}).timed_out, "no ride retry on a capable server");
    expired = true;
    Check(xb::Post(kBob, "/lb/v1", data).status == 401 && !xb::Xuid() && posts == 3, "expired session invalidated once");
    Check(!xb::Update(true).message.empty(), "expiry visible");
    std::puts("xb_live_test: all checks passed");
}

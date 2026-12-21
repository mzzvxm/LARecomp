// Host check of the shared online version preflight, the failed-join re-query
// and the range cache. Uses a fake relay on 127.0.0.1; no game or SDK.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
#define CLOSESOCK closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
#define CLOSESOCK close
#define SOCKET_ERROR -1
#endif

#include "online_preflight.h"
#include "online_range_cache.h"
#include "online_switch_check.h"
#include "online_toast_notice.h"
#include "relay_info.h"

namespace ov = larecomp::online_version;

namespace {
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", what);
    }
}

#pragma pack(push, 1)
struct RangeMsg {
    uint32_t magic;
    uint32_t version;
    uint8_t type;
    uint32_t token;
    uint32_t min_version;
    uint32_t max_version;
};
#pragma pack(pop)
static_assert(sizeof(RangeMsg) == 21, "range query and answer are 21 bytes");

struct FakeRelay {
    socket_t sock = static_cast<socket_t>(~0);
    uint16_t port = 0;
    std::atomic<bool> stop{false};
    std::thread thread;
    std::mutex mutex;
    bool answer = false;
    uint32_t min_version = 0, max_version = 0;
    std::atomic<int> queries{0};

    bool Start() {
        sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == static_cast<socket_t>(~0)) return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(0x7f000001);
        addr.sin_port = 0;
        if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
        socklen_t len = sizeof(addr);
        if (getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return false;
        port = ntohs(addr.sin_port);
        thread = std::thread([&] {
            while (!stop.load()) {
                fd_set rd;
                FD_ZERO(&rd);
                FD_SET(sock, &rd);
                timeval tv{0, 20000};
                if (select(int(sock) + 1, &rd, nullptr, nullptr, &tv) <= 0) continue;
                uint8_t buf[64] = {};
                sockaddr_in from{};
                socklen_t from_len = sizeof(from);
                const int n = int(recvfrom(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                           reinterpret_cast<sockaddr*>(&from), &from_len));
                if (n <= 0) continue;
                RangeMsg q{};
                if (n != int(sizeof(q))) continue;
                std::memcpy(&q, buf, sizeof(q));
                if (q.magic != 0x3230434Du || q.version != 5 || q.type != 33) continue;
                queries.fetch_add(1);
                bool send_answer;
                uint32_t mn, mx;
                {
                    std::lock_guard<std::mutex> lk(mutex);
                    send_answer = answer;
                    mn = min_version;
                    mx = max_version;
                }
                if (!send_answer) continue;
                RangeMsg a{};
                a.magic = 0x3230434Du;
                a.version = 5;
                a.type = 34;
                a.token = q.token;
                a.min_version = mn;
                a.max_version = mx;
                sendto(sock, reinterpret_cast<const char*>(&a), sizeof(a), 0,
                       reinterpret_cast<const sockaddr*>(&from), from_len);
            }
        });
        return true;
    }
    void Set(bool on, uint32_t mn, uint32_t mx) {
        std::lock_guard<std::mutex> lk(mutex);
        answer = on;
        min_version = mn;
        max_version = mx;
    }
    ~FakeRelay() {
        stop.store(true);
        if (thread.joinable()) thread.join();
        if (sock != static_cast<socket_t>(~0)) CLOSESOCK(sock);
    }
};

void TestPreflightAndFailedJoin() {
    FakeRelay relay;
    Check(relay.Start(), "fake relay starts");
    // Unknown at the first check: a relay that ignores type 33 is compatible.
    const ov::PreflightResult first = ov::Preflight([&] { return larecomp::relay_info::QueryRange("127.0.0.1", relay.port, 150); });
    Check(!first && first.reason == nullptr && first.message == nullptr,
          "first check: unknown old relay is compatible");
    // Then the relay is restored to a refusing range: the failed join requery shows the words.
    relay.Set(true, 2, 3);
    std::string why = "server_unreachable";
    std::string message = "The server did not answer.";
    const bool refused = ov::VersionFailureAfterJoin(
        [&] { return larecomp::relay_info::QueryRange("127.0.0.1", relay.port, 150); }, &why, &message);
    Check(refused && why == ov::kVersionTooOldReason && message == ov::kTooOldText,
          "failed join requery: unknown first, refusing range second, too-old words come out");
    Check(std::string(ov::kTooOldText) ==
              "Your version of LARecomp is too old for this server. Update the game, then try again.",
          "too-old sentence is the shared one");
    relay.Set(true, 0, 0);
    why = "online_failed";
    message = "generic";
    Check(ov::VersionFailureAfterJoin(
              [&] { return larecomp::relay_info::QueryRange("127.0.0.1", relay.port, 150); }, &why, &message) &&
              why == ov::kVersionTooNewReason && message == ov::kTooNewText,
          "failed join requery: too-new words come out");
    relay.Set(true, 1, 1);
    why = "server_unreachable";
    message = "The server did not answer.";
    Check(!ov::VersionFailureAfterJoin(
              [&] { return larecomp::relay_info::QueryRange("127.0.0.1", relay.port, 150); }, &why, &message) &&
              why == "server_unreachable" && message == "The server did not answer.",
          "failed join requery: a fitting relay keeps the original failure");
    const ov::PreflightResult fit = ov::Preflight([&] { return ov::Range{1, 1, true}; });
    Check(!fit && !ov::PreflightForFit(ov::Fit::kUnknown) && !ov::PreflightForFit(ov::Fit::kFits) &&
              ov::PreflightForFit(ov::Fit::kTooOld).reason == ov::kVersionTooOldReason &&
              ov::PreflightForFit(ov::Fit::kTooNew).reason == ov::kVersionTooNewReason,
          "shared preflight maps fits and mismatches");
}

void TestCachedQueryRange() {
    FakeRelay known;
    Check(known.Start(), "known fake relay starts");
    known.Set(true, 2, 3);
    const ov::Range a = larecomp::relay_info::CachedQueryRange("127.0.0.1", known.port, 150);
    const ov::Range b = larecomp::relay_info::CachedQueryRange("127.0.0.1", known.port, 150);
    Check(a.known && a.min == 2 && a.max == 3 && b.known && b.min == 2 && b.max == 3 && known.queries.load() == 1,
          "CachedQueryRange keeps a known range 3 s (second call hits the cache)");
    const ov::PreflightResult cached = ov::Preflight(
        [&] { return larecomp::relay_info::CachedRange("127.0.0.1", known.port); });
    Check(cached && cached.reason == ov::kVersionTooOldReason && cached.message == ov::kTooOldText &&
              known.queries.load() == 1,
          "CachedRange reads the shared cache for the guest-thread preflight without a query");
    Check(!larecomp::relay_info::CachedRange("127.0.0.1", known.port + 1).known,
          "CachedRange miss is unknown/compatible without resolving or querying");

    FakeRelay silent;
    Check(silent.Start(), "silent fake relay starts");
    const auto t0 = std::chrono::steady_clock::now();
    const ov::Range u1 = larecomp::relay_info::CachedQueryRange("127.0.0.1", silent.port, 120);
    const auto t1 = std::chrono::steady_clock::now();
    const ov::Range u2 = larecomp::relay_info::CachedQueryRange("127.0.0.1", silent.port, 120);
    const auto t2 = std::chrono::steady_clock::now();
    const auto first_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    const auto second_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
    Check(!u1.known && !u2.known && first_ms >= 90 && second_ms < 60,
          "CachedQueryRange caches an old relay's unknown timeout 60 s");
}

void TestRangeCacheClock() {
    ov::RangeCache cache;
    const ov::RangeCache::TimePoint base{};
    cache.Store("known", ov::Range{2, 3, true}, base);
    Check(cache.Lookup("known", base + std::chrono::milliseconds(2999)).has_value(),
          "known range kept just under 3 s");
    Check(!cache.Lookup("known", base + std::chrono::milliseconds(3000)).has_value(),
          "known range expires at 3 s");
    cache.Store("unknown", ov::Range{}, base);
    Check(cache.Lookup("unknown", base + std::chrono::milliseconds(59999)).has_value(),
          "unknown range kept just under 60 s");
    Check(!cache.Lookup("unknown", base + std::chrono::milliseconds(60000)).has_value(),
          "unknown range expires at 60 s");
    ov::RangeCache many;
    for (int i = 0; i < 512; ++i)
        many.Store("key" + std::to_string(i), ov::Range{1, 1, true}, base);
    Check(many.size() == 512, "cache holds 512 entries");
    many.Store("extra", ov::Range{1, 1, true}, base);
    Check(many.size() == 1 && !many.Lookup("key0", base).has_value() &&
              many.Lookup("extra", base).has_value(),
          "cache clears at 512 entries");
}

void TestSwitchCheckColdCache() {
    FakeRelay relay;
    Check(relay.Start(), "cold-cache relay starts");
    relay.Set(true, 2, 3);
    ov::Range cached;
    Check(!larecomp::relay_info::LookupCachedRange("127.0.0.1", relay.port, &cached),
          "cold cache miss is reported as a miss");
    ov::OnlineSwitchCheck check;
    bool online_on = false;
    const uint64_t gen = check.Begin(0, 60000);
    Check(check.checking() && check.Poll(0).outcome == ov::SwitchOutcome::kPending,
          "cold cache starts checking the relay");
    std::thread worker([&] {
        const ov::Range range = larecomp::relay_info::CachedQueryRange("127.0.0.1", relay.port, 150);
        check.Finish(gen, range);
    });
    ov::SwitchPoll result;
    for (int i = 0; i < 1000; ++i) {
        result = check.Poll(i);
        if (result.outcome != ov::SwitchOutcome::kPending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    worker.join();
    Check(result.outcome == ov::SwitchOutcome::kRefuse && result.reason == ov::kVersionTooOldReason &&
              result.message == ov::kTooOldText && std::string(result.message) ==
                  "Your version of LARecomp is too old for this server. Update the game, then try again.",
          "cold cache refusing range gives the too-old words");
    if (result.outcome == ov::SwitchOutcome::kAllow || result.outcome == ov::SwitchOutcome::kTimeout)
        online_on = true;
    Check(!online_on && !check.checking(), "cold cache refusal leaves online off");
    Check(larecomp::relay_info::LookupCachedRange("127.0.0.1", relay.port, &cached) &&
              cached.known && cached.min == 2 && cached.max == 3,
          "warm cache now has the refusing range");
    const ov::PreflightResult warm = ov::PreflightForRange(cached);
    Check(warm && warm.message == ov::kTooOldText, "warm cache refusal gives the same words");

    // A cold cache and a fitting relay allows switching on after the query.
    FakeRelay fitting;
    Check(fitting.Start(), "fitting relay starts");
    fitting.Set(true, 1, 1);
    ov::Range fresh;
    Check(!larecomp::relay_info::LookupCachedRange("127.0.0.1", fitting.port, &fresh),
          "fitting relay cache is cold");
    const uint64_t gen_ok = check.Begin(1000, 60000);
    Check(check.checking(), "second check starts");
    std::thread worker_ok([&] {
        const ov::Range range = larecomp::relay_info::CachedQueryRange("127.0.0.1", fitting.port, 150);
        check.Finish(gen_ok, range);
    });
    ov::SwitchPoll allow;
    for (int i = 0; i < 1000; ++i) {
        allow = check.Poll(1000 + i);
        if (allow.outcome != ov::SwitchOutcome::kPending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    worker_ok.join();
    Check(allow.outcome == ov::SwitchOutcome::kAllow, "cold cache fitting relay allows the switch on");

    // The time limit allows the switch (old relay unknown) and a late answer is ignored.
    const uint64_t gen_timeout = check.Begin(2000, 100);
    const ov::SwitchPoll timed_out = check.Poll(2101);
    Check(timed_out.outcome == ov::SwitchOutcome::kTimeout, "cold cache query respects the time limit");
    Check(!check.Finish(gen_timeout, ov::Range{2, 3, true}) &&
              check.Poll(2102).outcome == ov::SwitchOutcome::kIdle,
          "late answer after the time limit is ignored");
    const uint64_t gen_cancel = check.Begin(3000, 10000);
    check.Cancel();
    Check(!check.Finish(gen_cancel, ov::Range{2, 3, true}) && check.checking() == false,
          "cancelled check ignores its late answer");
}

void TestToastNoticeHold() {
    larecomp::ToastNotice held;
    held.Post("words", 1000, false);
    Check(held.Draw(60000) == "words", "notice posted before the pop-up draws is held to the first frame");
    Check(held.Draw(64000) == "words", "held notice keeps 5 s from the first frame");
    Check(held.Draw(65000).empty(), "held notice expires 5 s after the first frame");
    larecomp::ToastNotice live;
    live.Post("words", 1000, true);
    Check(live.Draw(2000) == "words" && live.Draw(6000).empty(), "notice after the pop-up draws shows 5 s");
    larecomp::ToastNotice replace;
    replace.Post("old", 1000, true);
    replace.Post("new", 5000, true);
    Check(replace.Draw(7000) == "new" && replace.Draw(10000).empty(), "a new notice resets the 5 s");
    larecomp::ToastNotice blank;
    blank.Post("", 1000, true);
    Check(blank.Draw(1000).empty(), "an empty notice is ignored");
    larecomp::ToastNotice pending_replace;
    pending_replace.Post("first", 0, false);
    pending_replace.Post("second", 100, false);
    Check(pending_replace.Draw(50000) == "second" && pending_replace.Draw(55000).empty(),
          "a newer held notice replaces the older one and still waits for the first frame");
}
}  // namespace

int main() {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
    TestPreflightAndFailedJoin();
    TestCachedQueryRange();
    TestRangeCacheClock();
    TestSwitchCheckColdCache();
    TestToastNoticeHold();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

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

    bool Start(int drop = 0, int delay_ms = 0) {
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
        thread = std::thread([&, drop, delay_ms] {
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
                const int index = queries.fetch_add(1);
                if (index < drop) continue;
                if (index == drop && delay_ms) std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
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
    relay.Set(true, 4, 5);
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
    relay.Set(true, 3, 3);
    why = "server_unreachable";
    message = "The server did not answer.";
    Check(!ov::VersionFailureAfterJoin(
              [&] { return larecomp::relay_info::QueryRange("127.0.0.1", relay.port, 150); }, &why, &message) &&
              why == "server_unreachable" && message == "The server did not answer.",
          "failed join requery: a fitting relay keeps the original failure");
    const ov::PreflightResult fit = ov::Preflight([&] { return ov::Range{3, 3, true}; });
    Check(!fit && !ov::PreflightForFit(ov::Fit::kUnknown) && !ov::PreflightForFit(ov::Fit::kFits) &&
              ov::PreflightForFit(ov::Fit::kTooOld).reason == ov::kVersionTooOldReason &&
              ov::PreflightForFit(ov::Fit::kTooNew).reason == ov::kVersionTooNewReason,
          "shared preflight maps fits and mismatches");
}

// The refusal is for the version that server would be spoken to with.
void TestSpokenPreflight() {
    const auto of = [](uint32_t mn, uint32_t mx) { return ov::PreflightForRange(ov::Range{mn, mx, true}); };
    Check(!of(2, 2) && !of(3, 3) && !of(2, 3) && !of(1, 9) && !ov::PreflightForRange(ov::Range{}),
          "2 to 2 and 3 to 3 both take this game, as does a server that does not say");
    Check(of(1, 1).reason == ov::kVersionTooNewReason && of(4, 4).reason == ov::kVersionTooOldReason,
          "1 to 1 and 4 to 4 take no version it speaks");
}

void TestCachedQueryRange() {
    FakeRelay known;
    Check(known.Start(), "known fake relay starts");
    known.Set(true, 4, 5);
    const ov::Range a = larecomp::relay_info::CachedQueryRange("127.0.0.1", known.port, 150);
    const ov::Range b = larecomp::relay_info::CachedQueryRange("127.0.0.1", known.port, 150);
    Check(a.known && a.min == 4 && a.max == 5 && b.known && b.min == 4 && b.max == 5 && known.queries.load() == 1,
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

void TestConnectionRange() {
    using namespace std::chrono;
    using larecomp::relay_info::ConnectionRange;
    FakeRelay loss, slow, old;
    loss.Set(true, 3, 3);
    slow.Set(true, 3, 3);
    Check(loss.Start(2) && slow.Start(0, 900) && old.Start(), "connection relays start");
    Check(ov::Spoken(ConnectionRange("127.0.0.1", loss.port)) == 3 && loss.queries == 3,
          "third question survives two lost packets");
    Check(ov::Spoken(ConnectionRange("127.0.0.1", slow.port)) == 3, "a 900 ms first reply still counts");
    const auto start = steady_clock::now();
    const auto silent = ConnectionRange("127.0.0.1", old.port);
    const auto elapsed = steady_clock::now() - start;
    Check(!silent.known && ov::Spoken(silent) == 2 && old.queries == 3 && elapsed < milliseconds(1600),
          "silent server falls back to two within the connection budget plus scheduling tolerance");
    larecomp::relay_info::CachedQueryRange("127.0.0.1", old.port, 100);
    old.Set(true, 3, 3);
    Check(ov::Spoken(ConnectionRange("127.0.0.1", old.port)) == 3, "connection ignores a cached timeout");
}

void TestRangeCacheClock() {
    ov::RangeCache cache;
    const ov::RangeCache::TimePoint base{};
    cache.Store("known", ov::Range{4, 5, true}, base);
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
        many.Store("key" + std::to_string(i), ov::Range{3, 3, true}, base);
    Check(many.size() == 512, "cache holds 512 entries");
    many.Store("extra", ov::Range{3, 3, true}, base);
    Check(many.size() == 1 && !many.Lookup("key0", base).has_value() &&
              many.Lookup("extra", base).has_value(),
          "cache clears at 512 entries");
}

void TestSwitchCheckColdCache() {
    FakeRelay relay;
    Check(relay.Start(), "cold-cache relay starts");
    relay.Set(true, 4, 5);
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
    const ov::SwitchAction refused_action = ov::ActionForOutcome(result.outcome);
    if (refused_action.switch_on) online_on = true;
    Check(!online_on && refused_action.show_words && !refused_action.switch_on && !check.checking(),
          "cold cache refusal leaves online off and shows the words");
    Check(larecomp::relay_info::LookupCachedRange("127.0.0.1", relay.port, &cached) &&
              cached.known && cached.min == 4 && cached.max == 5,
          "warm cache now has the refusing range");
    const ov::PreflightResult warm = ov::PreflightForRange(cached);
    Check(warm && warm.message == ov::kTooOldText, "warm cache refusal gives the same words");

    // A cold cache and a fitting relay allows switching on after the query.
    FakeRelay fitting;
    Check(fitting.Start(), "fitting relay starts");
    fitting.Set(true, 3, 3);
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
    const ov::SwitchAction allow_action = ov::ActionForOutcome(allow.outcome);
    Check(allow.outcome == ov::SwitchOutcome::kAllow && allow_action.switch_on && !allow_action.show_words,
          "cold cache fitting relay allows the switch on");

    // The time limit allows the switch (old relay unknown) and a late answer is ignored.
    const uint64_t gen_timeout = check.Begin(2000, 100);
    Check(check.Finish(gen_timeout, ov::Range{3, 3, true}), "answer arrives before the poll");
    const ov::SwitchPoll timed_out = check.Poll(2101);
    Check(timed_out.outcome == ov::SwitchOutcome::kTimeout &&
              ov::ActionForOutcome(timed_out.outcome).switch_on,
          "the time limit wins over a late answer and allows the old-relay switch");
    Check(!check.Finish(gen_timeout, ov::Range{4, 5, true}) &&
              check.Poll(2102).outcome == ov::SwitchOutcome::kIdle,
          "late answer after the time limit is ignored");
    const uint64_t gen_cancel = check.Begin(3000, 10000);
    check.Cancel();
    Check(!check.Finish(gen_cancel, ov::Range{4, 5, true}) && check.checking() == false,
          "cancelled check ignores its late answer");
}

void TestSwitchActionsAndF4Sequence() {
    Check(!ov::ActionForOutcome(ov::SwitchOutcome::kIdle).switch_on &&
              !ov::ActionForOutcome(ov::SwitchOutcome::kIdle).show_words &&
              !ov::ActionForOutcome(ov::SwitchOutcome::kPending).switch_on &&
              !ov::ActionForOutcome(ov::SwitchOutcome::kPending).show_words,
          "action: idle and pending keep online off and show nothing");
    Check(ov::ActionForOutcome(ov::SwitchOutcome::kAllow).switch_on &&
              !ov::ActionForOutcome(ov::SwitchOutcome::kAllow).show_words &&
              ov::ActionForOutcome(ov::SwitchOutcome::kTimeout).switch_on &&
              !ov::ActionForOutcome(ov::SwitchOutcome::kTimeout).show_words,
          "action: allow and timeout switch on");
    Check(!ov::ActionForOutcome(ov::SwitchOutcome::kRefuse).switch_on &&
              ov::ActionForOutcome(ov::SwitchOutcome::kRefuse).show_words,
          "action: refusal stays off and shows the words");

    // The cvar change-function rules: guarded writes (including the nested
    // callback after a refusal), a pending check's off without an off request,
    // and a real off/on.
    const auto sync_nested = ov::DecideOnlineCvarChange(true, true, false, false);
    Check(sync_nested.action == ov::OnlineCvarAction::kIgnore && sync_nested.clear_reset,
          "cvar: synchronous nested reset is ignored and clears the reset flag");
    const auto deferred_nested = ov::DecideOnlineCvarChange(false, true, false, false);
    Check(deferred_nested.action == ov::OnlineCvarAction::kIgnore && deferred_nested.clear_reset,
          "cvar: deferred nested reset is ignored and clears the reset flag");
    Check(ov::DecideOnlineCvarChange(false, false, false, true).action ==
              ov::OnlineCvarAction::kCancelPendingOff,
          "cvar: off while checking cancels without an off request");
    Check(ov::DecideOnlineCvarChange(false, false, false, false).action == ov::OnlineCvarAction::kOff &&
              ov::DecideOnlineCvarChange(false, false, true, false).action == ov::OnlineCvarAction::kOn,
          "cvar: normal off and on");

    // F4 writes the setting true before the callback. A cold miss must not
    // request anything while checking; a refusal shows the words, resets the
    // setting and makes no request; a fit requests the switch after the check.
    FakeRelay refusing;
    Check(refusing.Start(), "F4 fake relay starts");
    refusing.Set(true, 4, 5);
    ov::Range cold;
    Check(!larecomp::relay_info::LookupCachedRange("127.0.0.1", refusing.port, &cold), "F4 cache is cold");
    ov::OnlineSwitchCheck check;
    bool setting_on = true;  // F4 wrote true before the change callback ran
    bool request_on = false;
    auto run_f4_check = [&](FakeRelay& relay) {
        const uint64_t gen = check.Begin(0, 60000);
        const ov::SwitchPoll pending = check.Poll(0);
        const ov::SwitchAction pending_action = ov::ActionForOutcome(pending.outcome);
        if (pending_action.switch_on) request_on = true;
        if (pending_action.show_words) setting_on = false;
        std::thread worker([&] {
            const ov::Range range = larecomp::relay_info::CachedQueryRange("127.0.0.1", relay.port, 150);
            check.Finish(gen, range);
        });
        ov::SwitchPoll result;
        for (int i = 0; i < 1000; ++i) {
            result = check.Poll(1 + i);
            if (result.outcome != ov::SwitchOutcome::kPending) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        worker.join();
        const ov::SwitchAction action = ov::ActionForOutcome(result.outcome);
        if (action.show_words) setting_on = false;
        if (action.switch_on) request_on = true;
        if (pending_action.switch_on || pending_action.show_words) return ov::SwitchPoll{};
        return result;
    };
    const ov::SwitchPoll refused = run_f4_check(refusing);
    Check(refused.outcome == ov::SwitchOutcome::kRefuse && refused.message == ov::kTooOldText &&
              !setting_on && !request_on,
          "F4 cold cache pending makes no request; refusal shows words, resets setting and stays off");
    FakeRelay fitting;
    Check(fitting.Start(), "F4 fitting relay starts");
    fitting.Set(true, 3, 3);
    request_on = false;
    const ov::SwitchPoll fit = run_f4_check(fitting);
    Check(fit.outcome == ov::SwitchOutcome::kAllow && request_on,
          "F4 cold cache fitting range makes the on request after the check");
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
    TestSpokenPreflight();
    TestCachedQueryRange();
    TestConnectionRange();
    TestRangeCacheClock();
    TestSwitchCheckColdCache();
    TestSwitchActionsAndF4Sequence();
    TestToastNoticeHold();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

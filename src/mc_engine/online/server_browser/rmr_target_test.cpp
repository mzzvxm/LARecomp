// Checks target selection and the guard used when a queued request or retry runs.
#include "../rate_my_ride/rmr_target.h"
#include "../rate_my_ride/execute_rule.h"
#include "../online_toast_worker.h"

#include <cstdio>
#include <cstdlib>

void Check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}
int main() {
    using namespace rmr::client;
    Check(!ResolveTargetRule("example:42", 31002, false, "relay:10").remote, "explicit target while offline");
    Check(!ResolveTargetRule("", 31002, false, "relay:10").remote, "relay while offline");
    Check(!ResolveTargetRule("local", 31002, true, "relay:10").remote, "forced local");
    auto explicit_target = ResolveTargetRule("http://example:42/path", 31002, true, "relay:10");
    Check(explicit_target.remote && explicit_target.host == "example" && explicit_target.port == 42, "explicit target");
    auto relay_target = ResolveTargetRule("", 32000, true, "relay:10");
    Check(relay_target.remote && relay_target.host == "relay" && relay_target.port == 32000, "relay uses RMR port");
    Check(ResolveTargetRule("host", -1, true, "").port == rmr::kDefaultPort, "invalid port default");
    Check(!ResolveTargetRule("", 31002, true, "").remote, "empty relay is local");
    int posts = 0, locals = 0, missing = 0;
    auto local = [&] { ++locals; return 7; };
    auto offline = [] { return false; };
    Check(ExecuteRide(true, offline, [&] { ++posts; return 0; }, local) == 7 && posts == 0,
          "queued ride stays local offline");
    auto post = [&](int, int&) { ++posts; return PostAction::kRetry; };
    auto mark = [&] { ++missing; };
    auto wait = [](int) {};
    Check(ExecuteLeaderboard(true, false, 3, offline, post, local, mark, wait, -1) == 7 && posts == 0,
          "queued leaderboard stays local offline");
    int checks = 0;
    auto toggles = [&] { return ++checks <= 2; };
    Check(ExecuteLeaderboard(true, false, 3, toggles, post, local, mark, wait, -1) == -1 && posts == 1,
          "leaderboard stops before retry when offline");
    posts = 0;
    auto not_found = [&](int, int&) { ++posts; return PostAction::kNotFound; };
    // A ride request goes again only when the server cannot have run it, or it changes nothing.
    Check(RideRetrySafe(false, false, 0, false), "nothing went out: a write goes again");
    Check(RideRetrySafe(true, true, 400, false), "400 is a request the server could not read");
    Check(RideRetrySafe(true, true, 503, false), "503 is a connection the server refused unread");
    Check(!RideRetrySafe(true, true, 404, true), "any other answer is final");
    Check(!RideRetrySafe(true, false, 0, false), "a write with no answer may have run");
    Check(RideRetrySafe(true, false, 0, true), "a read with no answer goes again");
    // A leaderboard write may add to a sum: it goes again only when the server cannot have run it. A read always goes again.
    Check(LeaderboardRetrySafe(true, false, false, 0), "a write that never went out goes again");
    Check(!LeaderboardRetrySafe(true, true, false, 0), "a write that went out and got no answer does not go again");
    Check(!LeaderboardRetrySafe(true, true, true, 500), "a write answered 500 does not go again");
    Check(LeaderboardRetrySafe(true, true, true, 503) && LeaderboardRetrySafe(true, true, true, 400),
          "a write the server refused unread goes again");
    Check(LeaderboardRetrySafe(false, true, false, 0) && LeaderboardRetrySafe(false, true, true, 500),
          "a read goes again whatever went wrong");
    int tries = 0, waits = 0;
    auto count_wait = [&](int) { ++waits; };
    RetryRide(3, [] { return true; }, [&](int) { return ++tries < 2 ? RideAttempt::kRetry : RideAttempt::kDone; },
              count_wait);
    Check(tries == 2 && waits == 1, "a ride request stops once done");
    tries = waits = 0;
    RetryRide(3, [] { return true; }, [&](int) { ++tries; return RideAttempt::kRetry; }, count_wait);
    Check(tries == 3 && waits == 2, "a ride request stops after the last attempt, with no wait after it");
    tries = waits = 0;
    RetryRide(3, offline, [&](int) { ++tries; return RideAttempt::kRetry; }, count_wait);
    Check(tries == 1 && waits == 1, "a ride request is not sent again once offline");
    Check(ExecuteLeaderboard(true, false, 3, [] { return true; }, not_found, local, mark, wait, -1) == 7 &&
          posts == 1 && missing == 1 && locals == 3, "404 falls back to local");
    int queries = 0;
    larecomp::PollOnlineToast(true, true, [] { return false; }, [&] { ++queries; });
    Check(queries == 0, "offline toast must not query or fetch an icon");
    larecomp::PollOnlineToast(true, true, [] { return true; }, [&] { ++queries; });
    Check(queries == 1, "online toast must query");
    std::puts("PASS remote target rules and toast gate");
}

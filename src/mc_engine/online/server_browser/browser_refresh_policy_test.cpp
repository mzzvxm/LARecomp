// Host check of browser_refresh_policy.h. Build larecomp_browser_refresh_policy_test and run it; exit 0 = passed.
// -DTEST_WITHOUT_FIX swaps in the old behaviour (a fixed 8 s, no backoff, no cached list) to show the checks fail.
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>

#ifdef TEST_WITHOUT_FIX
#include <map>
namespace larecomp::browser {
struct RefreshPolicy {
  static constexpr int64_t kAutoBaseMs = 8000, kJitterMs = 0, kBackoffMaxMs = 8000, kMasterTtlMs = 0;
  void Finished(bool) {}
  int failures() const { return 0; }
  int64_t AutoDelayMs(uint32_t) const { return 8000; }
};
template <typename Answer>
class MasterCache {
 public:
  const Answer* Find(const std::string&, int64_t, bool) const { return nullptr; }
  void Store(const std::string&, const Answer&, int64_t) {}
};
}  // namespace larecomp::browser
#else
#include "browser_refresh_policy.h"
#endif

namespace {
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) { ++g_failed; std::printf("FAIL: %s\n", what); }
}
}  // namespace

int main() {
    using namespace larecomp::browser;
    {
        RefreshPolicy p;
        std::set<int64_t> seen;
        int64_t lo = INT64_MAX, hi = 0;
        for (uint32_t r = 0; r < 20000; r += 7) {
            const int64_t d = p.AutoDelayMs(r * 2654435761u);
            seen.insert(d);
            if (d < lo) lo = d;
            if (d > hi) hi = d;
        }
        Check(lo >= 20000, "a healthy automatic refresh waits at least 20 s");
        Check(hi <= 25000, "and at most 25 s");
        Check(seen.size() > 100, "the wait is spread by jitter, players do not arrive together");
    }
    {
        RefreshPolicy p;
        const int64_t healthy = p.AutoDelayMs(0);
        p.Finished(false);
        const int64_t one = p.AutoDelayMs(0);
        p.Finished(false);
        const int64_t two = p.AutoDelayMs(0);
        Check(one >= 2 * healthy && two >= 2 * one, "each failed refresh doubles the wait");
        for (int i = 0; i < 30; ++i) p.Finished(false);
        Check(p.AutoDelayMs(0) == 120000 && p.AutoDelayMs(5000) == 125000, "the wait stops at 2 minutes (plus jitter)");
        p.Finished(true);
        Check(p.AutoDelayMs(0) == healthy, "one good answer ends the backoff");
    }
    {
        MasterCache<int> c;
        const std::string m = "master:31003";
        Check(c.Find(m, 0, false) == nullptr, "nothing cached at first");
        c.Store(m, 7, 1000);
        const int* hit = c.Find(m, 1000 + 30000, false);
        Check(hit && *hit == 7, "an automatic refresh reuses the list of the last 30 s");
        Check(c.Find(m, 1000 + 61000, false) == nullptr, "and not one older than a minute");
        Check(c.Find(m, 1000 + 1000, true) == nullptr, "a refresh the player asked for never takes the cached list");
        Check(c.Find("other:31003", 2000, false) == nullptr, "the cache is per address");
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

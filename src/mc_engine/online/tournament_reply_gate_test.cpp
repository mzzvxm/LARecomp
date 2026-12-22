// Host check of tournament_reply_gate.h. Build larecomp_tournament_reply_gate_test and run it; exit 0 = passed.
// -DTEST_WITHOUT_FIX replaces the gate with the old behaviour (every reply is applied at the next tick) to show the checks fail.
#include <cstdint>
#include <cstdio>

#ifdef TEST_WITHOUT_FIX
namespace tournament {
class ReplyGate {
 public:
  static constexpr int64_t kAwayMs = 3000;
  static constexpr int64_t kMaxAgeMs = 120000;
  struct Stamp { uint32_t seq = 0; uint32_t epoch = 0; uint32_t owner = 0; int64_t born_ms = 0; };
  enum class Verdict { kApply, kKeep, kDrop };
  void Tick(uint32_t, int64_t) {}
  Stamp Begin(int, uint32_t, int64_t) { return {}; }
  Verdict Judge(int, const Stamp&, uint32_t, int64_t) { return Verdict::kApply; }
};
}  // namespace tournament
#else
#include "tournament_reply_gate.h"
#endif

namespace {
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) { ++g_failed; std::printf("FAIL: %s\n", what); }
}
using tournament::ReplyGate;
using V = ReplyGate::Verdict;
constexpr int kMenu = 0, kPrize = 1;
constexpr uint32_t kA = 0x40001000, kB = 0x40002000;
}  // namespace

int main() {
    {  // the normal case
        ReplyGate g;
        g.Tick(kA, 1000);
        const auto st = g.Begin(kMenu, kA, 1000);
        Check(g.Judge(kMenu, st, kA, 1100) == V::kApply, "a reply to the machine that is still ticking is applied");
    }
    {  // a newer request of the same kind owns the pointers now
        ReplyGate g;
        g.Tick(kA, 1000);
        const auto first = g.Begin(kMenu, kA, 1000);
        const auto second = g.Begin(kMenu, kA, 1500);
        Check(g.Judge(kMenu, first, kA, 1600) == V::kDrop, "the answer to a superseded request is dropped");
        Check(g.Judge(kMenu, second, kA, 1600) == V::kApply, "the answer to the latest request is applied");
    }
    {  // the other kind is not affected
        ReplyGate g;
        g.Tick(kA, 1000);
        const auto menu = g.Begin(kMenu, kA, 1000);
        const auto prize = g.Begin(kPrize, 0, 1000);
        Check(g.Judge(kMenu, menu, kA, 1100) == V::kApply && g.Judge(kPrize, prize, kA, 1100) == V::kApply,
              "a request of one kind does not supersede the other kind");
    }
    {  // too old
        ReplyGate g;
        g.Tick(kA, 0);
        const auto st = g.Begin(kMenu, kA, 0);
        Check(g.Judge(kMenu, st, kA, ReplyGate::kMaxAgeMs + 1) == V::kDrop, "a reply older than the limit is dropped");
    }
    {  // the menu was left: the machine does not tick any more, then another one is allocated at the same address
        ReplyGate g;
        g.Tick(kA, 1000);
        const auto st = g.Begin(kMenu, kA, 1000);
        g.Tick(kA, 1000 + ReplyGate::kAwayMs + 500);  // back after a long gap: a new visit of the menu
        Check(g.Judge(kMenu, st, kA, 6000) == V::kDrop, "a reply made before the menu was left is dropped at the same address");
    }
    {  // another machine ticks (the stats manager's) while the asker is not ticking: keep, do not apply and do not lose it
        ReplyGate g;
        g.Tick(kA, 1000);
        const auto st = g.Begin(kMenu, kA, 1000);
        g.Tick(kB, 1100);
        Check(g.Judge(kMenu, st, kB, 1100) == V::kKeep, "a reply waits for the tick of its own machine");
        g.Tick(kA, 1200);
        Check(g.Judge(kMenu, st, kA, 1200) == V::kApply, "and is applied on it");
    }
    {  // a different machine is allocated while the reply is on its way
        ReplyGate g;
        g.Tick(kA, 1000);
        const auto st = g.Begin(kMenu, kA, 1000);
        g.Tick(kB, 1100);
        g.Tick(kB, 1200);
        Check(g.Judge(kMenu, st, kB, 1200) != V::kApply, "a reply is never applied to another machine's tick");
    }
    {  // owner unknown: only the sequence and age rules
        ReplyGate g;
        const auto st = g.Begin(kPrize, 0, 100);
        Check(g.Judge(kPrize, st, kB, 200) == V::kApply, "a reply of no particular machine is applied at any tick");
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

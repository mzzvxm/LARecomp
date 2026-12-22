// Host check of tournament_reply_gate.h. Build larecomp_tournament_reply_gate_test and run it; exit 0 = passed.
#include <cstdio>
#include "tournament_reply_gate.h"

namespace {
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) { ++g_failed; std::printf("FAIL: %s\n", what); }
}
using tournament::ReplyGate;
using V = ReplyGate::Verdict;
constexpr ReplyGate::Machine start{0x40001000, 7, 0x40003000, 0x40004000};
constexpr ReplyGate::Machine wait{start.owner, 8, start.records, start.status};
constexpr int64_t late = ReplyGate::kMaxAgeMs + 1001;
}  // namespace

int main() {
    ReplyGate g, prize;
    auto seq = g.Begin(start, 1000);
    Check(g.Tick(wait, 4500) == V::kKeep, "a pause does not end the visit");
    Check(g.Finish(seq, 4600), "the reply is accepted");
    Check(g.Tick({}, late) == V::kKeep, "another machine cannot take the reply");
    Check(g.Tick(wait, late) == V::kApply, "a completed reply survives a long pause");
    Check(g.Tick(wait, late) == V::kKeep, "only applied once");

    seq = g.Begin(start, 1000);
    g.Finish(seq, 1001);
    Check(g.Tick(start, 1002) == V::kDrop, "an immediate reopen at the same address drops a queued reply");
    Check(g.Tick(wait, 1003) == V::kKeep, "the new visit does not get it");
    seq = g.Begin(start, 1000);
    Check(g.Tick(start, 1001) == V::kDrop && !g.Finish(seq, 1002), "reset before the reply arrives");
    seq = g.Begin(start, 1000);
    const auto next = g.Begin(start, 1001);
    Check(!g.Finish(seq, 1002) && g.Finish(next, 1003), "only the newest request can finish");
    Check(g.Tick({wait.owner, 8, 0, wait.status}, 1004) == V::kDrop, "the record array changed");
    seq = g.Begin(start, 1000);
    g.Finish(seq, 1001);
    Check(g.Tick({wait.owner, 8, wait.records, 0}, 1002) == V::kDrop, "the status changed");

    seq = g.Begin(start, 1000);
    Check(g.Tick({}, late) == V::kKeep && g.Tick(wait, late) == V::kFail, "a live request times out on its own tick");
    Check(!g.Finish(seq, late + 1), "a timeout is final");
    seq = g.Begin(start, 1000);
    Check(g.Finish(seq, late) && g.Tick(wait, late) == V::kFail, "a late completion fails the read");
    seq = g.Begin({start.owner, 1, start.records, start.status}, 1000);
    const auto rewards = prize.Begin({}, 1000);
    Check(prize.Finish(rewards, 1001) && prize.Tick(wait, 1002) == V::kApply, "prizes work on any tick");
    Check(g.Finish(seq, 1002) && g.Tick({wait.owner, 2, wait.records, wait.status}, 1003) == V::kApply,
          "prizes leave the other read alone");
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

// The identity worker's timing: the normal renewal, and asking again after the relay says it no longer knows the player.
//
// Build: cmake --build <build dir> --target larecomp_identity_schedule_test, then run it (exit 0 = passed).
#include <cstdio>

#include "identity_schedule.h"

namespace {

using larecomp::identity::Schedule;
using std::chrono::milliseconds;
using std::chrono::seconds;
using Time = Schedule::Clock::time_point;

int g_failures = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++g_failures;
}

const Time kStart = Time{} + std::chrono::hours(1);

// How often a pass would run over `span` while the relay keeps saying "not verified" (once every 8 s, as the friends
// sync does) and no pass helps.
int PassesWhileRefused(Schedule& s, Time from, seconds span) {
    int passes = 0;
    for (auto t = from; t < from + span; t += milliseconds(100)) {
        if ((t - from) % seconds(8) == seconds(0)) s.Lost(t, 0.0);
        if (!s.Due(t)) continue;
        s.Starting(t);
        ++passes;
        s.Passed(t, seconds(300), true);
    }
    return passes;
}

}  // namespace

int main() {
    {
        Schedule s;
        Check(s.Due(kStart), "the first pass is due at once");
        s.Passed(kStart, seconds(300), true);
        Check(!s.Due(kStart + seconds(299)) && s.Due(kStart + seconds(300)), "a normal lease renews at half time");
    }
    for (const double random : {0.0, 0.5, 1.0}) {
        Schedule s;
        s.Passed(kStart, seconds(300), true);
        const Time lost = kStart + seconds(30);
        s.Lost(lost, random);
        Check(s.Next() >= lost + Schedule::kSpreadMin && s.Next() <= lost + Schedule::kSpreadMax,
              "a lost admission is renewed inside the spread");
        const Time due = s.Next();
        s.Lost(lost + milliseconds(200), 1.0);
        Check(s.Next() == due, "a second report does not move the waiting retry");
        s.Starting(due);
        s.Passed(due, seconds(300), true);
        Check(s.Next() == due + seconds(300), "one renewal, then the normal lease");
    }
    {
        Schedule a, b;
        a.Passed(kStart, seconds(300), true);
        b.Passed(kStart, seconds(300), true);
        a.Lost(kStart + seconds(30), 0.1);
        b.Lost(kStart + seconds(30), 0.9);
        Check(a.Next() != b.Next(), "players do not all ask at the same moment");
    }
    {
        Schedule s;
        s.Passed(kStart, seconds(600), false);
        s.Lost(kStart + seconds(30), 0.0);
        Check(s.Next() == kStart + seconds(600), "a name that was never verified is not asked about again");
        s.Passed(kStart, seconds(300), true);
        s.Lost(kStart + seconds(1), 0.0);
        Check(s.Next() == kStart + seconds(300), "a report in flight while the proof landed is ignored");
    }
    {
        Schedule s;
        s.Passed(kStart, seconds(300), true);
        const int first = PassesWhileRefused(s, kStart + seconds(30), seconds(60));
        Check(first >= 1 && first <= 4, "a few passes in the first minute");
        const int hour = PassesWhileRefused(s, kStart + seconds(90), seconds(3600));
        Check(hour >= 1 && hour <= 3600 / 250, "refusals that go on back off");
        s.Confirmed();
        const Time again = kStart + seconds(5000);
        s.Lost(again, 1.0);
        Check(s.Next() <= again + Schedule::kSpreadMax, "once confirmed, the next loss is quick again");
    }
    {
        Schedule s;
        s.Passed(kStart, seconds(300), true);
        s.Lost(kStart + seconds(30), 0.0);
        s.Reset();
        Check(s.Next() == Time{}, "going offline cancels the retry");
        s.Passed(kStart + seconds(40), seconds(60), false);
        s.Lost(kStart + seconds(50), 0.0);
        Check(s.Next() == kStart + seconds(100), "and forgets that the old server had verified us");
    }
    std::printf("identity schedule: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}

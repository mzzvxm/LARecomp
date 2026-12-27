// The identity worker's timing: the normal renewal, and asking again after the relay says it no longer knows the player.
//
// Build: cmake --build <build dir> --target larecomp_identity_schedule_test, then run it (exit 0 = passed).
#include <cstdio>
#include <cstring>
#include <string>

#include "identity_notice.h"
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
    {
        larecomp::identity::LookTimer look;
        Check(look.Due(kStart), "the nick server is asked when the game goes online");
        look.Asked(kStart, true);
        Check(!look.Due(kStart + std::chrono::minutes(179)) && look.Due(kStart + std::chrono::hours(3)),
              "and again after three hours");
        look.Asked(kStart, false);
        Check(!look.Due(kStart + std::chrono::minutes(9)) && look.Due(kStart + std::chrono::minutes(10)),
              "sooner when it gave no answer");
        look.Reset();
        Check(look.Due(kStart), "at once on another server");
    }
    {
        using larecomp::identity::Check;
        using larecomp::identity::NameNoticeLines;
        for (const Check quiet : {Check::kOff, Check::kWorking, Check::kNoAnswer, Check::kNotChecked, Check::kVerified})
            ::Check(NameNoticeLines(quiet, "", true).empty(), "nothing to say while the name is fine or unknown");
        const struct {
            Check check;
            const char* master;
            bool stored;
            const char* says;
        } cases[] = {
            {Check::kMasterDown, "down", true, "name server does not answer"},
            {Check::kFailed, "", false, "could not save its key"},
            {Check::kFailed, "bad_clock", true, "clock"},
            {Check::kFailed, "bad_nick", true, "another name"},
            {Check::kFailed, "rate_limited", true, "Too many requests"},
            {Check::kFailed, "storage_error", true, "My profile shows why"},
            {Check::kTaken, "taken", true, "Someone else owns"},
            {Check::kClaimPending, "pending", true, "still moving"},
        };
        for (const auto& c : cases) {
            std::string all;
            for (const char* line : NameNoticeLines(c.check, c.master, c.stored)) {
                ::Check(std::strlen(line) <= 36, line);
                all += std::string(line) + " ";
            }
            ::Check(all.find("not verified") != std::string::npos && all.find(c.says) != std::string::npos, c.says);
        }
    }
    std::printf("identity schedule: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}

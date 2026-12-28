// stream_queue.h without the game: which streaming requests are set aside and when they are tried again.

#include <cstdio>
#include <vector>

#include "stream_queue.h"

namespace {

using mcla::hooks::StreamQueueRules;
using Failed = StreamQueueRules::Failed;

int g_failures = 0, g_checks = 0;

void Expect(bool ok, const char* what) {
    ++g_checks;
    if (ok) return;
    std::printf("FAILED: %s\n", what);
    ++g_failures;
}

// The scheduler of sub_821D3A68 and the city of sub_822D5A30, one step a frame at 60 a second. Requests that never fit, a city that wants `want`
// sectors and pages one out every fourth frame once three frames in a row found no memory.
struct Game {
    StreamQueueRules rules{};
    std::vector<uint32_t> stuck;
    bool use_rules = true;
    uint64_t frame = 0;
    int sectors = 30, want = 30, failed_in_a_row = 0, fewest = 30;

    void Step() {
        const uint64_t now = 1000 + frame * 1000 / 60;
        bool no_memory = false, gate_open = true;
        for (const uint32_t r : stuck) gate_open &= use_rules && rules.Aside(r);
        bool tried = false;
        for (const uint32_t r : stuck) {
            if (use_rules && rules.PassOver(r, now)) continue;
            if (tried) continue;
            tried = true;
            no_memory = !use_rules || rules.OnNoMemory(r, now) == Failed::kKeepTrying;
        }
        failed_in_a_row = no_memory ? failed_in_a_row + 1 : 0;
        if (failed_in_a_row > 2 && frame % 4 == 0 && sectors > 0) --sectors;
        if (!tried && gate_open && sectors < want && frame % 10 == 0) ++sectors;
        fewest = sectors < fewest ? sectors : fewest;
        if (frame % 60 == 0) rules.Prune(now);
        ++frame;
    }
    void Run(int seconds) {
        for (int i = 0; i < seconds * 60; ++i) Step();
    }
};

}  // namespace

int main() {
    {
        Game game{.stuck = {1}, .use_rules = false};
        game.Run(60);
        Expect(game.sectors == 0, "the game's own rule: one request that never fits empties the city");
    }
    {
        Game game{.stuck = {1}};
        game.Run(15);
        Expect(game.fewest >= 14, "one request takes at most sixteen sectors before it is set aside");
        Expect(game.sectors == 30, "and the city is whole again");
        game.fewest = 30;
        game.Run(300);
        Expect(game.fewest >= 14 && game.rules.AsideCount() <= 1, "later tries take no more than the first");
    }
    {
        Game game{.stuck = {1, 2, 3, 4, 5, 6, 7, 8}};
        game.Run(15);
        Expect(game.fewest >= 12, "eight requests together take no more than one");
        Expect(game.sectors == 30, "and the city comes back with eight waiting");
    }
    {
        StreamQueueRules rules{};
        uint64_t waited = 0;
        Expect(rules.OnNoMemory(7, 1000) == Failed::kKeepTrying && !rules.PassOver(7, 1016), "a request that just failed is tried again at once");
        Expect(!rules.OnStarted(7, 1100, waited) && waited == 100, "one that then fits was never set aside");
        Expect(!rules.Aside(7), "and is forgotten");
    }
    {
        StreamQueueRules rules{};
        uint64_t now = 1000, waited = 0;
        while (rules.OnNoMemory(7, now) == Failed::kKeepTrying) now += 10;
        Expect(now - 1000 >= StreamQueueRules::kPatienceMs, "a fast frame rate does not shorten the patience");
        Expect(rules.Aside(7) && rules.PassOver(7, now + 100), "set aside: passed over");
        Expect(rules.Report(7) && !rules.Report(7), "one line for each request");
        Expect(!rules.PassOver(7, now + 1000) && rules.Aside(7), "looked at again after a moment, still not in the city's way");
        Expect(rules.OnStarted(7, now + 1000, waited) && waited == now, "the memory came");
        Expect(rules.AsideCount() == 0, "nothing is left set aside");
    }
    {
        StreamQueueRules rules{};
        uint64_t now = 1000;
        while (rules.OnNoMemory(7, now) == Failed::kKeepTrying) now += 16;
        rules.Prune(now + StreamQueueRules::kForgetMs + 1);
        Expect(rules.AsideCount() == 0 && !rules.PassOver(7, now + 6000), "a request the game took out of the queue is forgotten");
        Expect(rules.OnNoMemory(9, now + 7000) == Failed::kKeepTrying, "and the next one gets the full patience");
        Expect(rules.OnNoMemory(9, now + 7016) == Failed::kKeepTrying && rules.OnNoMemory(9, now + 7032) == Failed::kKeepTrying, "all of it");
    }
    if (g_failures != 0) return 1;
    std::printf("stream_queue: all %d checks passed\n", g_checks);
    return 0;
}

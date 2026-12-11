#include "pad_diagnostics.h"

#include <cstdio>
#include <cstdlib>

static void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "pad_diagnostics_test: FAIL: %s\n", what);
        std::exit(1);
    }
}

using larecomp::pad_diagnostics::Counters;
using larecomp::pad_diagnostics::Sticks;

struct FakeDevice {
    Counters& counters;
    unsigned writes = 0, clock_reads = 0;
    bool Write(bool answer, uint64_t call_us, uint64_t completion_us) {
        const bool trace = counters.Enabled();
        const uint64_t start = trace ? (++clock_reads, 100000) : 0;
        const uint64_t generation = trace ? counters.BeginWrite(start) : 0;
        ++writes;  // the device is always called and its answer is returned unchanged
        if (generation) counters.EndWrite(generation, call_us, completion_us, answer);
        return answer;
    }
};

int main() {
    Counters c;
    FakeDevice d{c};
    Check(!d.Write(false, 11000, 25000) && d.Write(true, 2, 5), "device answers with diagnostic off");
    c.Poll(100, 0, true, {0, 0, 0, 0});
    c.RumbleRequest(0);
    auto s = c.Take(200);
    Check(d.writes == 2 && d.clock_reads == 0 && s.polls == 0 && s.rumble_requests == 0 &&
          s.writes_started == 0 && s.writes_completed == 0, "off does not clock or count");

    c.Enable(true);
    Check(d.Write(true, 10000, 10000), "accepted write");
    Check(!d.Write(false, 10001, 50001), "refused write");
    c.RumbleRequest(0);
    c.RumbleRequest(2);
    const Sticks centre{0, 0, 0, 0}, left{-32768, 0, 0, 0};
    c.Poll(1000000, 0, true, centre);
    c.Poll(1100000, 1, false, centre);
    c.Poll(1200000, 0, true, centre);
    c.Poll(1300000, 0, true, left);
    c.Poll(1400000, 0, true, left);
    s = c.Take(1500000);
    Check(s.writes_started == 2 && s.writes_completed == 2 && s.write_failures == 1, "write counts");
    Check(s.syscall_total_us == 20001 && s.syscall_max_us == 10001 && s.syscall_over_10ms == 1,
          "WriteFile durations and strict 10 ms threshold");
    Check(s.completion_total_us == 60001 && s.completion_max_us == 50001 && s.completion_over_10ms == 1,
          "completion durations");
    Check(s.polls == 5 && s.polls_user0 == 4 && s.poll_failures == 0 && s.longest_unchanged_us == 200000 &&
          s.latest_sticks_valid && s.latest_sticks == left && s.rumble_requests == 2 && s.rumble_user0 == 1,
          "polls, unchanged run and rumble count");
    c.Poll(2100000, 0, true, left);  // the run spans reporting windows
    s = c.Take(2200000);
    Check(s.longest_unchanged_us == 800000 && s.polls == 1 && s.rumble_requests == 0, "cross-window run");
    c.Poll(2300000, 0, false, centre);
    c.Poll(2400000, 0, true, left);
    s = c.Take(2500000);
    Check(s.poll_failures == 1 && s.longest_unchanged_us == 0, "failure breaks run");

    const uint64_t old = c.BeginWrite(2600000);
    s = c.Take(2630000);
    Check(s.write_in_flight && s.write_age_us == 30000, "pending write age");
    c.Enable(false);
    c.Enable(true);
    c.EndWrite(old, 20000, 50000, false);
    s = c.Take(2700000);
    Check(!s.write_in_flight && s.writes_completed == 0 && s.write_failures == 0, "toggle excludes old completion");
    std::puts("pad_diagnostics_test: PASS");
}

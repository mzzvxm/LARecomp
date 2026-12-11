#include "steering_trace_core.h"
#include <cstdio>
#include <cstdlib>

using namespace mc::steering_trace;
static void Check(bool b) { if (!b) std::abort(); }
int main() {
    Gate gate;
    Summary summary;
    auto fake = [&](Sample s) { if (!gate.Enabled()) return; summary.Add(s); };
    fake({.step=.008f, .before=0, .encoded_input=.004f, .decoded=0, .has_ramp=true, .has_roundtrip=true});
    Check(summary.updates == 0 && summary.lost == 0);
    gate.enabled.store(true);
    fake({.step=.008f, .before=0, .encoded_input=.004f, .decoded=0, .has_ramp=true, .has_roundtrip=true});
    fake({.step=.010f, .before=0, .encoded_input=-.006f, .decoded=0, .has_ramp=true, .has_roundtrip=true});
    fake({.step=.018f, .before=0, .encoded_input=.01f, .decoded=.008f, .has_ramp=true, .has_roundtrip=true});
    fake({.step=.007f, .before=0, .encoded_input=.004f, .decoded=0, .has_ramp=true, .has_roundtrip=false});
    Check(summary.updates == 4 && summary.lost == 3 && summary.fully_lost == 2 && summary.max_lost == .006f);
    Check(summary.min_step == .007f && summary.max_step == .018f);
    Summary overshoot;
    overshoot.Add({.step=.008f, .before=.008f, .encoded_input=.009f, .decoded=0, .has_ramp=true, .has_roundtrip=true});
    Check(std::fabs(overshoot.max_lost - .001f) < .000001f);
    gate.enabled.store(false);
    fake({.step=.001f});
    Check(summary.updates == 4);
    std::puts("steering_trace_test: PASS");
}

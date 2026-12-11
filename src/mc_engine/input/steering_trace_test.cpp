#include "steering_trace_core.h"
#include <cstdio>
#include <cstdlib>

using namespace mc::steering_trace;
static void Check(bool b) { if (!b) std::abort(); }
int main() {
    Gate gate;
    Summary summary;
    auto fake = [&](Sample s) { if (gate.Enabled()) summary.Add(s); };
    const Sample restored{.step=.008f, .before=0, .encoded_input=.004f, .decoded=0, .after=.004f,
                          .has_ramp=true, .has_roundtrip=true, .has_after=true};
    fake(restored);
    Check(summary.updates == 0 && summary.quantized == 0 && summary.discarded == 0);
    gate.enabled.store(true);
    fake(restored);
    fake({.step=.010f, .before=0, .encoded_input=-.006f, .decoded=0, .after=-.006f,
          .has_ramp=true, .has_roundtrip=true, .has_after=true});
    Check(summary.quantized == 2 && summary.discarded == 0 && summary.max_quantization == .006f);
    fake({.step=.018f, .before=0, .encoded_input=.004f, .decoded=0, .after=0,
          .has_ramp=true, .has_roundtrip=true, .has_after=true});
    fake({.step=.007f, .before=0, .encoded_input=-.006f, .decoded=0, .after=0,
          .has_ramp=true, .has_roundtrip=true, .has_after=true});
    Check(summary.quantized == 4 && summary.discarded == 2 && summary.fully_discarded == 2 &&
          summary.max_discarded == .006f);
    fake({.step=.009f, .before=0, .encoded_input=.004f, .decoded=0,
          .has_ramp=true, .has_roundtrip=true});  // no control-end observation
    Check(summary.quantized == 5 && summary.discarded == 2);
    fake({.step=.008f, .before=0, .encoded_input=.004f, .after=0,
          .has_ramp=true, .has_after=true});  // no encoder observation
    Check(summary.quantized == 5 && summary.discarded == 2);
    Check(summary.min_step == .007f && summary.max_step == .018f);
    Summary overshoot;
    overshoot.Add({.step=.008f, .before=.008f, .encoded_input=.009f, .decoded=0, .after=0,
                   .has_ramp=true, .has_roundtrip=true, .has_after=true});
    Check(std::fabs(overshoot.max_discarded - .001f) < .000001f);
    gate.enabled.store(false);
    fake({.step=.001f});
    Check(summary.updates == 6);
    std::puts("steering_trace_test: PASS");
}

// Checks target selection and the guard used when a queued request or retry runs.
#include "../rate_my_ride/rmr_target.h"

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
    Check(RemoteAllowed(true) && !RemoteAllowed(false), "queued job and every retry recheck");
    std::puts("PASS remote target rules");
}

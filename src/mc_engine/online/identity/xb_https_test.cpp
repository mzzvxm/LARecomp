// Run via xb_https_test.py. The fixture receives only dummy data.
#include "xb_https.h"
#include "xb_live.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace larecomp::xb {
rmr::net::PostResult LoopbackSession(uint16_t port, const char* method, std::string_view path);
rmr::net::PostResult Loopback(uint16_t port, std::string_view path, bool secure = false);
}

static void Check(bool ok, const char* label) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s\n", label);
    std::exit(1);
}

int main(int argc, char** argv) {
    using namespace larecomp::xb;
    Check((argc == 2 || argc == 3) && Available(), "run using xb_https_test.py with sign-in enabled");
    const auto port = static_cast<uint16_t>(std::atoi(argv[1]));
    Check(!Send("//localhost/", "{}", "").transport_ok &&
          !Send("/api/mcla/lb/v1", std::string(1024 * 1024 + 1, 'x'), "").transport_ok, "reject bad route or size");
    Check(LoopbackSession(port, "GET", "/api/sessions?title_id=545407F8").status == 200, "search by title");
    Check(LoopbackSession(port, "DELETE", "/api/sessions/8123456789ABCDEF").status == 204, "remove own room");
    Check(!LoopbackSession(port, "GET", "/api/sessions?title_id=545407F8&other=1").transport_ok &&
          !LoopbackSession(port, "DELETE", "/api/sessions/../account/logout").transport_ok &&
          !LoopbackSession(port, "GET", "/api/sync").transport_ok, "reject unexpected session routes");
    const auto echo = Loopback(port, "/api/mcla/lb/v1");
    Check(echo.transport_ok && echo.status == 200 && echo.body == std::vector<uint8_t>{'a', 0, 'b'}, "binary POST");
    const auto redirect = Loopback(port, "/redirect");
    Check(redirect.transport_ok && redirect.status == 307, "no redirects");
    const auto denied = Loopback(port, "/denied");
    Check(denied.transport_ok && denied.status == 401, "preserve HTTP errors");
    Check(Loopback(port, "/limit").body.size() == rmr::net::kMaxReplyBytes, "exact reply limit");
    const auto over = Loopback(port, "/over");
    Check(!over.transport_ok && over.body.empty() && over.error.find("too large") != std::string::npos, "reply cap");
    Check(!Loopback(port, "/plain", true).transport_ok, "no plaintext fallback");
    if (argc == 3) {
        const auto tls = Loopback(static_cast<uint16_t>(std::atoi(argv[2])), "/untrusted", true);
        Check(!tls.transport_ok && !tls.timed_out, "reject untrusted certificate");
    }
    const auto start = std::chrono::steady_clock::now();
    const auto slow = Loopback(port, "/slow");
    Check(slow.timed_out && !slow.transport_ok &&
          std::chrono::steady_clock::now() - start < std::chrono::seconds(3), "overall deadline on slow response");
    std::puts("xb_https_test: all checks passed");
}

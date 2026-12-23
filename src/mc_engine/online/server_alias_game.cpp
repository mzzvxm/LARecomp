#include "server_alias_game.h"

#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rex/logging/log_category.h>

#include "server_alias.h"
#include "server_alias_lookup.h"
#include "settings/larecomp_settings.h"

namespace larecomp::server_alias {
namespace {

constexpr const char* kServerSetting = "mcla_online_server";

std::vector<std::string> Lookup(const std::string& name) {
    std::vector<std::string> out = SystemLookup(name);
    REXLOG_INFO("[online] {} looked up: {}", name, out.empty() ? "no answer" : out.front().c_str());
    return out;
}

// The setting keeps the layer it has, so a value from the command line or the file does not become a
// change that a save would write.
// Runs on the title's starting thread, on whichever thread writes the setting (the change callback), and on
// the look-up thread when the server has moved. It touches only the setting and server_alias.h, both of which
// any thread may use; no guest memory and no window.
void KeepNumeric() {
    const std::string value = larecomp::cvar::GetFlagByName(kServerSetting);
    const std::string numeric = DialAddress(value);
    if (numeric != value && larecomp::cvar::ReplaceValue(kServerSetting, numeric))
        REXLOG_INFO("[online] {} is the official server: the online client is given {}", value, numeric);
}

}  // namespace

void StartForGame(Resolver resolve) {
    // For runs against local servers: "name,address[,ms]" in place of the official pair, the look-up answering
    // after ms. Only a loopback address is taken.
    if (const char* pair = std::getenv("LARECOMP_TEST_SERVER_PAIR")) {
        const std::string text = pair;
        const size_t comma = text.find(',');
        if (comma != std::string::npos && text.compare(comma + 1, 4, "127.") == 0) {
            const size_t second = text.find(',', comma + 1);
            SetPairForTests(text.substr(0, comma), text.substr(comma + 1, second - comma - 1));
            if (second != std::string::npos && !resolve) {
                const int delay_ms = std::atoi(text.c_str() + second + 1);
                resolve = [delay_ms](const std::string& name) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
                    return Lookup(name);
                };
            }
        }
    }
    LookedUpAtStart();
    KeepNumeric();
    larecomp::cvar::RegisterChangeCallback(kServerSetting,
                                           [](std::string_view, std::string_view) { KeepNumeric(); });
    StartLookup(resolve ? std::move(resolve) : Resolver(Lookup), KeepNumeric);
}

}  // namespace larecomp::server_alias

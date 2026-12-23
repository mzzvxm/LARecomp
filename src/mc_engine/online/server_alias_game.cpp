#include "server_alias_game.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include <rex/logging/log_category.h>

#include "server_alias.h"
#include "settings/larecomp_settings.h"

namespace larecomp::server_alias {
namespace {

constexpr const char* kServerSetting = "mcla_online_server";

std::vector<std::string> Lookup(const std::string& name) {
    std::vector<std::string> out;
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return out;
#endif
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(name.c_str(), nullptr, &hints, &res) == 0) {
        for (const addrinfo* it = res; it; it = it->ai_next) {
            char text[INET_ADDRSTRLEN] = {};
            const auto* in = reinterpret_cast<const sockaddr_in*>(it->ai_addr);
            if (inet_ntop(AF_INET, &in->sin_addr, text, sizeof(text))) out.emplace_back(text);
        }
        if (res) freeaddrinfo(res);
    }
    REXLOG_INFO("[online] {} looked up: {}", name, out.empty() ? "no answer" : out.front().c_str());
#ifdef _WIN32
    WSACleanup();
#endif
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
    // For runs against local servers: "name,address" in place of the official pair. Only a loopback
    // address is taken.
    if (const char* pair = std::getenv("LARECOMP_TEST_SERVER_PAIR")) {
        const std::string text = pair;
        const size_t comma = text.find(',');
        if (comma != std::string::npos && text.compare(comma + 1, 4, "127.") == 0)
            SetPairForTests(text.substr(0, comma), text.substr(comma + 1));
    }
    KeepNumeric();
    larecomp::cvar::RegisterChangeCallback(kServerSetting,
                                           [](std::string_view, std::string_view) { KeepNumeric(); });
    StartLookup(resolve ? std::move(resolve) : Resolver(Lookup), KeepNumeric);
}

}  // namespace larecomp::server_alias

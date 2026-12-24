#include "name_resolver_game.h"

#include <cstdint>
#include <string>
#include <string_view>

#include <rex/xam/title_channel.h>

// The socket headers come first: server_alias_lookup.h expects them.
#include "name_cache.h"
#include "server_alias_lookup.h"
#include "settings/larecomp_settings.h"

namespace larecomp::online {
namespace {

constexpr const char* kServerSetting = "mcla_online_server";

NameCache& Names() {
    static NameCache* names = new NameCache(server_alias::SystemLookup);  // never destroyed: a thread may still use it
    return *names;
}

// The host of "host" or "host:port". The official US name never reaches the system's lookup: the client is
// given its number (server_alias.h).
std::string HostOf(const std::string& server) {
    return server_alias::DialHost(server.substr(0, server.rfind(':')));
}

bool Resolve(const char* host, uint32_t* ipv4_network_order) {
    in_addr address{};
    if (inet_pton(AF_INET, host, &address) != 1) {
        const std::string found = Names().Address(host);
        if (found.empty() || inet_pton(AF_INET, found.c_str(), &address) != 1) return false;
    }
    *ipv4_network_order = address.s_addr;
    return true;
}

void Prepare(const std::string& server) {
    const std::string host = HostOf(server);
    in_addr address{};
    if (!host.empty() && inet_pton(AF_INET, host.c_str(), &address) != 1) Names().Prepare(host);
}

}  // namespace

void StartNameResolver() {
    rex::xam::SetHostResolver(Resolve);
    Prepare(larecomp::cvar::GetFlagByName(kServerSetting));
    larecomp::cvar::RegisterChangeCallback(
        kServerSetting, [](std::string_view, std::string_view value) { Prepare(std::string(value)); });
}

}  // namespace larecomp::online

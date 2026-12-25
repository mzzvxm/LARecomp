#include "name_resolver_game.h"

#include <cstdint>
#include <string>
#include <string_view>

#include <rex/xam/title_channel.h>

// The socket headers come first: server_alias_lookup.h expects them.
#include "server_alias_lookup.h"
#include "settings/larecomp_settings.h"

namespace larecomp::online {
namespace {

constexpr const char* kServerSetting = "mcla_online_server";

ServerNames& Names() {
    static ServerNames* names = new ServerNames(server_alias::SystemLookup);  // never destroyed: a thread may still use it
    return *names;
}

// The host of "host" or "host:port". The official US name never reaches the system's lookup: the client is
// given its number (server_alias.h).
std::string HostOf(const std::string& server) {
    return server_alias::DialHost(server.substr(0, server.rfind(':')));
}

bool Resolve(const char* host, uint32_t* ipv4_network_order) {
    std::string number;
    in_addr address{};
    if (!Names().Resolve(host, &number) || inet_pton(AF_INET, number.c_str(), &address) != 1) return false;
    *ipv4_network_order = address.s_addr;
    Names().Given(server_alias::DialHost(host));
    return true;
}

void Prepare(const std::string& server) { Names().Prepare(HostOf(server)); }

}  // namespace

void StartNameResolver() {
    rex::xam::SetHostResolver(Resolve);
    Prepare(larecomp::cvar::GetFlagByName(kServerSetting));
    larecomp::cvar::RegisterChangeCallback(
        kServerSetting, [](std::string_view, std::string_view value) { Prepare(std::string(value)); });
}

ServerNames::Step CheckServerName(const std::string& server) { return Names().Check(HostOf(server)); }

void EndServerNameWait() { Names().EndWait(); }

bool AwaitServerAddress(const std::string& host, std::string* number) {
    return Names().Await(server_alias::DialHost(host), number);
}

bool ClientIsOn(const std::string& server) { return Names().ClientOn(HostOf(server)); }

}  // namespace larecomp::online

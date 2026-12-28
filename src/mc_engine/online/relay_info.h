#pragma once
//
// What the relay says about itself: its name, how many games are on it, and
// its icon. Asked over the relay's own UDP port with message types the online
// client never uses (20..23, protocol header v5), so it reaches the relay
// through whatever tunnel the game traffic already goes through. A relay
// older than 16/10/2026 does not answer them; Query then reports !ok.
//

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "online_version.h"

namespace larecomp::relay_info {

struct Info {
    bool ok = false;        // the relay answered
    std::string name;       // its custom name, empty if none is set
    int players = -1;       // games registered on it
    int sessions = -1;      // of those, hosts with a live session
    int ping_ms = -1;       // round trip of the query
    uint32_t icon_size = 0; // 0 = no icon
    uint32_t icon_crc = 0;
    online_version::Range online_range;  // accepted version range; known=false for an old relay
};

// One query, waiting at most timeout_ms for the answer. Blocking.
Info Query(const std::string& host, uint16_t port, int timeout_ms);

// The icon (a PNG), fetched in chunks. Empty on any failure. Blocking.
std::vector<uint8_t> FetchIcon(const std::string& host, uint16_t port, uint32_t crc,
                               uint32_t size, int timeout_ms);

// The relay's accepted online version range (types 33/34). An old relay does
// not answer: known=false (compatible). Blocking.
inline constexpr int kConnectionRangeMs = 1500;
online_version::Range ConnectionRange(const std::string& host, uint16_t port);

online_version::Range QueryRange(const std::string& host, uint16_t port, int timeout_ms);

// The same cached per relay address, so a 3-second poll of an old relay
// does not pay its timeout every time.
online_version::Range CachedQueryRange(const std::string& host, uint16_t port, int timeout_ms);

// Cache-only lookup (no socket, no DNS): for the UI and guest threads. A miss
// is the unknown/compatible range.
online_version::Range CachedRange(const std::string& host, uint16_t port);

// True when a fresh cache entry exists (including a cached old-relay timeout);
// false on a miss. Never opens a socket or resolves a name.
bool LookupCachedRange(const std::string& host, uint16_t port, online_version::Range* out);

// mcla_online_server / mcla_online_port as the online client reads them:
// "host" or "host:port", the port cvar otherwise. The game only: defined in
// relay_info_config.cpp, which reads the settings (this file's other functions
// need nothing but sockets, so larecomp_online_tool builds them too).
void ConfiguredServer(std::string& host, uint16_t& port);
// The same reading of any value of the server setting.
void ServerFromSetting(const std::string& setting, std::string& host, uint16_t& port);

// The sizes of the legacy info answer (type 21) and the icon chunk (type 23) on the wire.
constexpr size_t kInfoMsgBytes = 73;
constexpr size_t kIconChunkMsgBytes = 1047;

}  // namespace larecomp::relay_info

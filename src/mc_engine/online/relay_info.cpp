#include "relay_info.h"
#include "socket_safety.h"
#include "online_range_cache.h"
#include "../../settings/immortal.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
static void CloseSocket(SocketHandle s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
static void CloseSocket(SocketHandle s) { close(s); }
#endif

#include "server_alias_lookup.h"

namespace larecomp::relay_info {
namespace {

// Must match server.cpp (the relay). The header is the relay protocol's v5
// MsgHeader; the bodies are this query's own, and the online client in the
// SDK neither sends nor expects them.
constexpr uint32_t kMagic = 0x3230434D;  // "MC02"
constexpr uint32_t kVersion = 5;
constexpr uint8_t kInfoQuery = 20;
constexpr uint8_t kInfo = 21;
constexpr uint8_t kIconQuery = 22;
constexpr uint8_t kIconChunk = 23;
constexpr uint8_t kRangeQuery = 33;
constexpr uint8_t kRangeAnswer = 34;
constexpr uint32_t kIconChunkBytes = 1024;
constexpr uint32_t kIconMaxBytes = 64 * 1024;

#pragma pack(push, 1)
struct Header {
    uint32_t magic;
    uint32_t version;
    uint8_t type;
};
struct InfoMsg {
    Header hdr;
    uint32_t token;
    uint16_t players;
    uint16_t sessions;
    uint32_t icon_size;
    uint32_t icon_crc;
    char name[48];
};
struct IconChunkMsg {
    Header hdr;
    uint32_t crc;
    uint32_t offset;
    uint32_t total;
    uint16_t len;
    uint8_t data[kIconChunkBytes];
};
struct RangeMsg {
    Header hdr;
    uint32_t token;
    uint32_t min_version;
    uint32_t max_version;
};
#pragma pack(pop)
// What the relay sends, byte for byte (the tool's --protocol reports them, its check pins them).
static_assert(sizeof(InfoMsg) == kInfoMsgBytes, "relay_info.h's size of the info answer is wrong");
static_assert(sizeof(IconChunkMsg) == kIconChunkMsgBytes, "relay_info.h's size of the icon chunk is wrong");
static_assert(sizeof(RangeMsg) == sizeof(Header) + 12, "range query and answer have one size");
// A query is padded to the size of its answer, so the relay never sends back
// more than it was sent.
using InfoQueryMsg = InfoMsg;
using IconQueryMsg = IconChunkMsg;

void EnsureWinsock() {
#ifdef _WIN32
    static bool started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    (void)started;
#endif
}

// A connected UDP socket to the relay, or kNoSocket.
SocketHandle Open(const std::string& host, uint16_t port) {
    EnsureWinsock();
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(larecomp::server_alias::ConnectHost(host).c_str(), service.c_str(), &hints, &res) != 0 || !res) return kNoSocket;
    SocketHandle s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != kNoSocket) larecomp::online::NoSigpipe(s);
    if (s != kNoSocket && connect(s, res->ai_addr, int(res->ai_addrlen)) != 0) {
        CloseSocket(s);
        s = kNoSocket;
    }
    freeaddrinfo(res);
    return s;
}

// Waits for one datagram; returns its length, or -1 on timeout or error.
int Receive(SocketHandle s, void* buf, int size, int timeout_ms) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s, &set);
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    if (select(int(s) + 1, &set, nullptr, nullptr, &tv) <= 0) return -1;
    return int(recv(s, static_cast<char*>(buf), size, 0));
}

void FillHeader(Header& h, uint8_t type) {
    h.magic = kMagic;
    h.version = kVersion;
    h.type = type;
}

bool HeaderIs(const Header& h, uint8_t type) {
    return h.magic == kMagic && h.version == kVersion && h.type == type;
}

std::mutex& g_range_cache_mutex = larecomp::Leak<std::mutex>();
online_version::RangeCache& g_range_cache = larecomp::Leak<online_version::RangeCache>();

std::string RangeKey(const std::string& host, uint16_t port) {
    return host + ":" + std::to_string(port);
}

}  // namespace

Info Query(const std::string& host, uint16_t port, int timeout_ms) {
    Info out;
    SocketHandle s = Open(host, port);
    if (s == kNoSocket) return out;

    static std::mt19937 rng{std::random_device{}()};
    InfoQueryMsg q{};
    FillHeader(q.hdr, kInfoQuery);
    q.token = rng();

    const auto sent = std::chrono::steady_clock::now();
    if (send(s, reinterpret_cast<const char*>(&q), int(sizeof(q)), larecomp::online::SendFlags()) ==
        int(sizeof(q))) {
        InfoMsg a{};
        int left = timeout_ms;
        while (left > 0) {
            const int n = Receive(s, &a, int(sizeof(a)), left);
            const auto now = std::chrono::steady_clock::now();
            const int elapsed = int(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - sent).count());
            if (n == int(sizeof(a)) && HeaderIs(a.hdr, kInfo) && a.token == q.token) {
                out.ok = true;
                out.ping_ms = elapsed;
                out.players = a.players;
                out.sessions = a.sessions;
                out.icon_size = a.icon_size;
                out.icon_crc = a.icon_crc;
                a.name[sizeof(a.name) - 1] = 0;
                out.name = a.name;
                break;
            }
            if (n < 0) break;
            left = timeout_ms - elapsed;
        }
    }
    CloseSocket(s);
    return out;
}

std::vector<uint8_t> FetchIcon(const std::string& host, uint16_t port, uint32_t crc,
                               uint32_t size, int timeout_ms) {
    std::vector<uint8_t> icon;
    if (size == 0 || size > kIconMaxBytes) return icon;
    SocketHandle s = Open(host, port);
    if (s == kNoSocket) return icon;

    icon.resize(size);
    uint32_t offset = 0;
    while (offset < size) {
        IconQueryMsg q{};
        FillHeader(q.hdr, kIconQuery);
        q.crc = crc;
        q.offset = offset;
        if (send(s, reinterpret_cast<const char*>(&q), int(sizeof(q)), larecomp::online::SendFlags()) !=
            int(sizeof(q)))
            break;
        IconChunkMsg a{};
        const int n = Receive(s, &a, int(sizeof(a)), timeout_ms);
        if (n < int(sizeof(a) - kIconChunkBytes) || !HeaderIs(a.hdr, kIconChunk) ||
            a.crc != crc || a.offset != offset || a.total != size || a.len == 0 ||
            a.len > kIconChunkBytes || offset + a.len > size)
            break;
        std::memcpy(icon.data() + offset, a.data, a.len);
        offset += a.len;
    }
    CloseSocket(s);
    if (offset != size) icon.clear();
    return icon;
}

static online_version::Range AskRange(const std::string& host, uint16_t port, int timeout_ms, int attempts) {
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::milliseconds;
    const auto start = Clock::now();
    const auto deadline = start + Ms(timeout_ms);
    online_version::Range out;
    SocketHandle s = Open(host, port);
    if (s == kNoSocket) return out;
    RangeMsg q{};
    FillHeader(q.hdr, kRangeQuery);
    q.token = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    // Reuse the socket and token so a delayed first answer is still useful.
    int sent = 0;
    while (Clock::now() < deadline) {
        if (sent < attempts && Clock::now() >= start + Ms(400 * sent)) {
            ++sent;
            if (send(s, reinterpret_cast<const char*>(&q), int(sizeof(q)), larecomp::online::SendFlags()) !=
                int(sizeof(q))) break;
        }
        const auto until = sent < attempts ? start + Ms(400 * sent) : deadline;
        const auto wait = std::chrono::ceil<Ms>(until - Clock::now()).count();
        if (wait <= 0) continue;
        uint8_t buf[sizeof(RangeMsg)] = {};
        const int n = Receive(s, buf, int(sizeof(buf)), int(wait));
        if (n < 0 && sent == attempts) break;
        if (n == int(sizeof(RangeMsg))) {
            RangeMsg a{};
            std::memcpy(&a, buf, sizeof(a));
            if (a.hdr.magic == kMagic && a.hdr.version == kVersion && a.hdr.type == kRangeAnswer &&
                a.token == q.token) {
                out.known = true;
                out.min = a.min_version;
                out.max = a.max_version;
                break;
            }
        }
    }
    CloseSocket(s);
    return out;
}

online_version::Range QueryRange(const std::string& host, uint16_t port, int timeout_ms) {
    return AskRange(host, port, timeout_ms, 1);
}

online_version::Range ConnectionRange(const std::string& host, uint16_t port) {
    return AskRange(host, port, kConnectionRangeMs, 3);
}

online_version::Range CachedQueryRange(const std::string& host, uint16_t port, int timeout_ms) {
    const std::string key = RangeKey(host, port);
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(g_range_cache_mutex);
        if (const auto hit = g_range_cache.Lookup(key, now)) return *hit;
    }
    const online_version::Range range = QueryRange(host, port, timeout_ms);
    {
        std::lock_guard<std::mutex> lk(g_range_cache_mutex);
        g_range_cache.Store(key, range, now);
    }
    return range;
}

online_version::Range CachedRange(const std::string& host, uint16_t port) {
    online_version::Range out;
    if (LookupCachedRange(host, port, &out)) return out;
    return online_version::Range{};
}

bool LookupCachedRange(const std::string& host, uint16_t port, online_version::Range* out) {
    const std::string key = RangeKey(host, port);
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(g_range_cache_mutex);
    if (const auto hit = g_range_cache.Lookup(key, now)) {
        if (out) *out = *hit;
        return true;
    }
    return false;
}

}  // namespace larecomp::relay_info

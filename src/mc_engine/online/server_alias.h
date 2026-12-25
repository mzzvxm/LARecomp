// The official server has a name and a numeric address, and both are the same server.
//
// The server moved from kFormerAddress to kBuiltInAddress. Settings files and typed addresses still hold the
// old number, so it keeps meaning the official server, and is not what gets dialled: that machine is now the
// European relay, which is only ever called by its own name, kEuropeName. The name has the last word: if it
// ever answers the old number again, the server is there.
//
// What the player sees, what is compared, proved to the nick server and saved uses the name. The online
// client (in the SDK) looks its server up on the thread that asked for the network, so its setting always
// holds the numeric address: that look-up returns at once. The name is looked up once at start on a thread
// nobody waits for, so that the numeric address follows the name if the server ever moves.
//
// Header only and free of the SDK: the game, the online tool and the tests use the same rules.
#pragma once

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace larecomp::server_alias {

inline constexpr const char* kName = "play.larecomp.com";
inline constexpr const char* kBuiltInAddress = "62.83.235.134";
inline constexpr const char* kFormerAddress = "62.83.162.74";
inline constexpr const char* kEuropeName = "eu.larecomp.com";

namespace detail {

struct State {
    std::mutex mutex;
    std::string name = kName;
    std::string europe = kEuropeName;       // empty in a test that has no second server
    std::string built_in = kBuiltInAddress;
    std::string current = kBuiltInAddress;  // what the SDK is given: the built-in one until the name says another
    std::string former = kFormerAddress;    // still means the official server when a file or a player has it
    bool looked_up_at_start = false;        // the game: nobody waits for the name
    bool asked = false;                     // otherwise the first connection asks it, once
    std::mutex asking;
};

// Never destroyed: the look-up thread may still be running when the program ends.
inline State& Get() {
    static State* state = new State;
    return *state;
}

inline bool SameText(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

// "host:port" into "host" and ":port" (empty without one).
inline std::pair<std::string, std::string> Split(const std::string& address) {
    const size_t colon = address.rfind(':');
    if (colon == std::string::npos) return {address, {}};
    return {address.substr(0, colon), address.substr(colon)};
}

}  // namespace detail

inline std::string Name() {
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.name;
}

// The other official server's name. Only tests have another, or none.
inline std::string EuropeName() {
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.europe;
}

inline bool IsOfficial(const std::string& host) {
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    return detail::SameText(host, s.name) || host == s.built_in || host == s.current ||
           (!s.former.empty() && host == s.former);
}

// The host as it is shown, compared, signed and saved.
inline std::string ShownHost(const std::string& host) { return IsOfficial(host) ? Name() : host; }

// The host to connect to where nobody may wait for a look-up.
inline std::string DialHost(const std::string& host) {
    if (!IsOfficial(host)) return host;
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.current;
}

// The same for "host" or "host:port"; the port is left as it is.
inline std::string ShownAddress(const std::string& address) {
    const auto [host, port] = detail::Split(address);
    return IsOfficial(host) ? Name() + port : address;
}

inline std::string DialAddress(const std::string& address) {
    const auto [host, port] = detail::Split(address);
    return IsOfficial(host) ? DialHost(host) + port : address;
}

// False for "a.b.c.d" text that no public server can have: this host, a private or link-local network, or
// multicast. Ad blockers and guest networks answer such addresses for names they block.
inline bool IsPublicAddress(const std::string& address) {
    int a = -1, b = -1;
    char dot = 0;
    std::istringstream in(address);
    if (!(in >> a >> dot >> b) || dot != '.') return false;
    if (a <= 0 || a == 10 || a == 127 || a >= 224) return false;
    if ((a == 100 && b >= 64 && b <= 127) || (a == 169 && b == 254)) return false;
    return !((a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168));
}

// What the name answered. An empty answer (the look-up failed) changes nothing, and so does one that still
// holds the address in use or only addresses that cannot be the server's. True when the address in use changed.
inline bool Adopt(const std::vector<std::string>& answers) {
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    for (const std::string& a : answers)
        if (a == s.current) return false;
    // A test pair lives on this machine, so its answers do too.
    const bool test_pair = !IsPublicAddress(s.built_in);
    for (const std::string& a : answers) {
        if (!test_pair && !IsPublicAddress(a)) continue;
        s.current = a;
        return true;
    }
    return false;
}

using Resolver = std::function<std::vector<std::string>(const std::string& name)>;

// Looks the name up on a thread of its own and returns at once. `moved` runs on that thread when the
// address in use changed.
inline void StartLookup(Resolver resolve, std::function<void()> moved) {
    std::thread([resolve = std::move(resolve), moved = std::move(moved), name = Name()] {
        if (Adopt(resolve(name)) && moved) moved();
    }).detach();
}

// The program looks the name up itself at its start, with StartLookup, and no connection waits for it.
inline void LookedUpAtStart() {
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.looked_up_at_start = true;
}

// The host to open a connection to. A number, or a name of the player's own, is left as it is. For the
// official name it is a number that needs no look-up: in the game the one in use; in a program that did not
// look the name up at its start, the name is asked first, for at most `limit`, and the built-in number stays
// when it has no useful answer in that time.
inline std::string ConnectHost(const std::string& host, const Resolver& resolve, std::chrono::milliseconds limit) {
    detail::State& s = detail::Get();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!detail::SameText(host, s.name)) return host;
        if (s.looked_up_at_start) return s.current;
    }
    {
        std::lock_guard<std::mutex> first(s.asking);
        if (!s.asked) {
            s.asked = true;
            auto done = std::make_shared<std::promise<void>>();
            std::future<void> answered = done->get_future();
            std::thread([resolve, done, name = Name()] {
                Adopt(resolve(name));
                done->set_value();
            }).detach();
            answered.wait_for(limit);
        }
    }
    return DialHost(host);
}

// Tests: another pair in place of the official one, and back with the official values as arguments. A test
// pair has no former address.
inline void SetPairForTests(const std::string& name, const std::string& address) {
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.name = name;
    s.built_in = address;
    s.current = address;
    const bool official = name == kName && address == kBuiltInAddress;
    s.former = official ? kFormerAddress : "";
    s.europe = official ? kEuropeName : "";
    s.looked_up_at_start = false;
    s.asked = false;
}

// A whole IPv4 address in 127.0.0.0/8 and nothing else: not a name that only begins like one.
inline bool IsLoopbackNumber(const std::string& text) {
    int parts = 0, value = 0, digits = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        const char c = i < text.size() ? text[i] : '.';
        if (c >= '0' && c <= '9' && digits < 3) {
            value = value * 10 + (c - '0');
            ++digits;
        } else if (c == '.' && digits > 0 && value <= 255 && (parts > 0 || value == 127)) {
            ++parts;
            value = digits = 0;
        } else {
            return false;
        }
    }
    return parts == 4;
}

// Tests: the second server of a test pair, a loopback address.
inline void SetEuropeForTests(const std::string& address) {
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.europe = address;
}

// Tests of the game: two loopback addresses in place of the two official servers. The official number, which is
// the game's default setting, means the first one too, so nothing of the official pair is left to connect to.
inline bool UseTestServers(const std::string& us, const std::string& europe) {
    if (!IsLoopbackNumber(us) || !IsLoopbackNumber(europe)) return false;
    SetPairForTests("official.test", us);
    SetEuropeForTests(europe);
    detail::State& s = detail::Get();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.former = kBuiltInAddress;
    return true;
}

// For runs against local servers: "name,address[,ms]" in LARECOMP_TEST_SERVER_PAIR puts them in place of the
// official pair, and LARECOMP_TEST_SERVER_EUROPE gives the pair a second server. Only loopback addresses are
// taken. Returns the ms a look-up should take to answer, -1 for no
// delay given.
inline int UseTestPairFromEnvironment() {
    const char* pair = std::getenv("LARECOMP_TEST_SERVER_PAIR");
    if (!pair) return -1;
    const std::string text = pair;
    const size_t comma = text.find(',');
    if (comma == std::string::npos) return -1;
    const size_t second = text.find(',', comma + 1);
    const std::string number = text.substr(comma + 1, second == std::string::npos ? second : second - comma - 1);
    if (!IsLoopbackNumber(number)) return -1;
    SetPairForTests(text.substr(0, comma), number);
    if (const char* europe = std::getenv("LARECOMP_TEST_SERVER_EUROPE"); europe && IsLoopbackNumber(europe))
        SetEuropeForTests(europe);
    return second == std::string::npos ? -1 : std::atoi(text.c_str() + second + 1);
}

}  // namespace larecomp::server_alias

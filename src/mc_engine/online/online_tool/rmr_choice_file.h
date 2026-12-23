// What the online tool found out about a server's Rate My Ride (rmr_fallback.h), kept between its calls: the
// tool is a new program each time. "Theirs" is kept for a day, so a short outage never sends the player's
// rating to the official server; "official" for ten minutes, so a closed port is waited for only now and
// then. A file that is missing, broken or cannot be written only means asking again.
//
// Beside that it keeps which of the two the rides were last listed from. A ride's number means something only
// on the server that listed it, so a write goes there however old the note is.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace larecomp::online_tool {

inline constexpr int64_t kKeepTheirsSeconds = 24 * 60 * 60;
inline constexpr int64_t kKeepOfficialSeconds = 10 * 60;
inline constexpr size_t kKeptServers = 16;

struct KeptChoice {
    std::string server;  // host:port
    bool theirs = false;
    int64_t at = 0;  // unix seconds
    bool listed = false;  // where the rides were last listed from; does not expire
};

inline bool StillGood(const KeptChoice& c, int64_t now) {
    if (c.listed) return true;
    const int64_t age = now - c.at;
    return age >= 0 && age < (c.theirs ? kKeepTheirsSeconds : kKeepOfficialSeconds);
}

inline std::vector<KeptChoice> ReadChoices(const std::filesystem::path& file) {
    std::vector<KeptChoice> out;
    std::ifstream in(file);
    std::string line;
    while (out.size() < 2 * kKeptServers && std::getline(in, line)) {
        std::istringstream fields(line);
        std::string server, which;
        int64_t at = 0;
        if (line.size() > 400 || !(fields >> server >> which >> at)) continue;
        const bool listed = which.rfind("listed-", 0) == 0;
        if (listed) which.erase(0, 7);
        if (which != "theirs" && which != "official") continue;
        out.push_back({server, which == "theirs", at, listed});
    }
    return out;
}

// The choice kept for `server`, when there is one that still holds.
inline std::optional<bool> Recall(const std::filesystem::path& file, const std::string& server, int64_t now) {
    if (file.empty()) return std::nullopt;
    for (const KeptChoice& c : ReadChoices(file))
        if (!c.listed && c.server == server && StillGood(c, now)) return c.theirs;
    return std::nullopt;
}

// Where the rides of `server`'s players were last listed from: true for `server` itself.
inline std::optional<bool> ListedFrom(const std::filesystem::path& file, const std::string& server) {
    if (file.empty()) return std::nullopt;
    for (const KeptChoice& c : ReadChoices(file))
        if (c.listed && c.server == server) return c.theirs;
    return std::nullopt;
}

// Puts `entry` first in the file, in place of the one of the same server and kind.
inline void Keep(const std::filesystem::path& file, const KeptChoice& entry) {
    if (file.empty() || entry.server.find_first_of(" \t\r\n") != std::string::npos) return;
    std::vector<KeptChoice> kept{entry};
    size_t of_kind[2] = {entry.listed ? 0u : 1u, entry.listed ? 1u : 0u};
    for (const KeptChoice& c : ReadChoices(file))
        if ((c.server != entry.server || c.listed != entry.listed) && StillGood(c, entry.at) &&
            of_kind[c.listed]++ < kKeptServers)
            kept.push_back(c);
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::filesystem::path temporary = file;
    temporary += ".new";
    {
        std::ofstream out(temporary, std::ios::trunc);
        for (const KeptChoice& c : kept)
            out << c.server << ' ' << (c.listed ? "listed-" : "") << (c.theirs ? "theirs" : "official") << ' ' << c.at << '\n';
        if (!out) return;
    }
    std::filesystem::rename(temporary, file, ec);
    if (ec) std::filesystem::remove(temporary, ec);
}

// Keeps what a question asked at `asked` found out, and says what holds now: a "theirs" that another call
// wrote since then stands, so a slow "official" does not take its place.
inline bool Remember(const std::filesystem::path& file, const std::string& server, bool theirs, int64_t asked, int64_t now) {
    if (!theirs && !file.empty())
        for (const KeptChoice& c : ReadChoices(file))
            if (!c.listed && c.server == server && c.theirs && c.at >= asked) return true;
    Keep(file, {server, theirs, now, false});
    return theirs;
}

inline void RememberList(const std::filesystem::path& file, const std::string& server, bool theirs, int64_t now) {
    Keep(file, {server, theirs, now, true});
}

}  // namespace larecomp::online_tool

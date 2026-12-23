// What the online tool found out about a server's Rate My Ride (rmr_fallback.h), kept between its calls: the
// tool is a new program each time. "Theirs" is kept for a day, so a short outage never sends the player's
// rating to the official server; "official" for ten minutes, so a closed port is waited for only now and
// then. A file that is missing, broken or cannot be written only means asking again.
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
};

inline bool StillGood(const KeptChoice& c, int64_t now) {
    const int64_t age = now - c.at;
    return age >= 0 && age < (c.theirs ? kKeepTheirsSeconds : kKeepOfficialSeconds);
}

inline std::vector<KeptChoice> ReadChoices(const std::filesystem::path& file) {
    std::vector<KeptChoice> out;
    std::ifstream in(file);
    std::string line;
    while (out.size() < kKeptServers && std::getline(in, line)) {
        std::istringstream fields(line);
        std::string server, which;
        int64_t at = 0;
        if (line.size() > 400 || !(fields >> server >> which >> at) || (which != "theirs" && which != "official")) continue;
        out.push_back({server, which == "theirs", at});
    }
    return out;
}

// The choice kept for `server`, when there is one that still holds.
inline std::optional<bool> Recall(const std::filesystem::path& file, const std::string& server, int64_t now) {
    if (file.empty()) return std::nullopt;
    for (const KeptChoice& c : ReadChoices(file))
        if (c.server == server && StillGood(c, now)) return c.theirs;
    return std::nullopt;
}

inline void Remember(const std::filesystem::path& file, const std::string& server, bool theirs, int64_t now) {
    if (file.empty() || server.find_first_of(" \t\r\n") != std::string::npos) return;
    std::vector<KeptChoice> kept{{server, theirs, now}};
    for (const KeptChoice& c : ReadChoices(file))
        if (c.server != server && StillGood(c, now) && kept.size() < kKeptServers) kept.push_back(c);
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::filesystem::path temporary = file;
    temporary += ".new";
    {
        std::ofstream out(temporary, std::ios::trunc);
        for (const KeptChoice& c : kept) out << c.server << ' ' << (c.theirs ? "theirs" : "official") << ' ' << c.at << '\n';
        if (!out) return;
    }
    std::filesystem::rename(temporary, file, ec);
    if (ec) std::filesystem::remove(temporary, ec);
}

}  // namespace larecomp::online_tool

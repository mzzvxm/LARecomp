#pragma once
//
// The crews of the website as the game keeps them: who carries which tag. No network and
// no guest memory here (crew_client.cpp asks for the list, crew_plates.cpp and the chat draw it).
//
// The answer is text lines: status=ok|same, version=<16 hex>, and one line per crew,
//   crew=TAG <tab> symbol <tab> RRGGBB <tab> name <tab> name ...
// with the names in NormalizeNick's form.
//

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "mc_engine/online/protocol/identity_protocol.h"

namespace larecomp::crew {

// Triangles, x y per vertex on a 1000 x 1000 grid, y down.
struct Symbol {
    const char* name;
    const int16_t* xy;
    int vertices;
};
// nullptr for a symbol newer than this build: the tag then goes without one.
const Symbol* FindSymbol(std::string_view name);

inline constexpr uint32_t kInk = 0x101112;  // the symbol and the letters

struct Look {
    std::string tag;
    std::string symbol;
    uint32_t rgb = 0;
    bool operator==(const Look&) const = default;
};

struct List {
    std::string version;
    std::vector<Look> crews;
    std::unordered_map<std::string, uint32_t> players;  // NormalizeNick -> index in crews

    const Look* Of(const std::string& nick) const {
        if (players.empty()) return nullptr;
        const auto it = players.find(identity::NormalizeNick(nick));
        return it == players.end() ? nullptr : &crews[it->second];
    }
};

inline constexpr size_t kMostCrews = 20000, kMostPlayers = 200000;

enum class Answer { kBad, kSame, kNew };

inline bool OnlyFrom(std::string_view text, std::string_view allowed) {
    return text.find_first_not_of(allowed) == std::string_view::npos;
}

// Reads an answer. `out` is filled for kNew only. A line that cannot be right is skipped.
inline Answer ReadList(std::string_view body, List& out) {
    List list;
    std::string_view status;
    while (!body.empty()) {
        const size_t end = body.find('\n');
        std::string_view line = body.substr(0, end);
        body.remove_prefix(end == std::string_view::npos ? body.size() : end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view key = line.substr(0, eq);
        std::string_view value = line.substr(eq + 1);
        if (key == "status") status = value;
        if (key == "version" && value.size() == 16 && OnlyFrom(value, "0123456789abcdef")) list.version = value;
        if (key != "crew" || list.crews.size() >= kMostCrews) continue;
        const auto next = [&value] {
            const size_t tab = value.find('\t');
            const std::string_view field = value.substr(0, tab);
            value.remove_prefix(tab == std::string_view::npos ? value.size() : tab + 1);
            return field;
        };
        const std::string_view tag = next(), symbol = next(), rgb = next();
        if (tag.size() < 2 || tag.size() > 4 || !OnlyFrom(tag, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")) continue;
        if (rgb.size() != 6 || !OnlyFrom(rgb, "0123456789abcdefABCDEF")) continue;
        const auto index = uint32_t(list.crews.size());
        while (!value.empty() && list.players.size() < kMostPlayers) {
            const std::string_view name = next();
            if (!name.empty() && name.size() <= identity::kNickMax) list.players.try_emplace(std::string(name), index);
        }
        list.crews.push_back({std::string(tag), std::string(symbol), uint32_t(std::strtoul(std::string(rgb).c_str(), nullptr, 16))});
    }
    if (status == "same") return Answer::kSame;
    if (status != "ok" || list.version.empty()) return Answer::kBad;
    out = std::move(list);
    return Answer::kNew;
}

}  // namespace larecomp::crew

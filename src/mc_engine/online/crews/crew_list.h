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
#include <string>
#include <unordered_map>
#include <vector>

#include "mc_engine/online/protocol/identity_protocol.h"

namespace larecomp::crew {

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

}  // namespace larecomp::crew

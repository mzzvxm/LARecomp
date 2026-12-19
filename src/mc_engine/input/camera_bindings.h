#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larecomp::camera_bindings {

struct Position {
    std::string keys;
    std::optional<int> view;
};
using Positions = std::array<Position, 5>;

// Inputs are the old mapper's parsed lists, after it has dropped unknown and
// empty keys and empty view tokens. The original text remains in its settings.
inline Positions migrate(const std::vector<std::string>& keys, const std::vector<int>& views) {
    Positions positions;
    for (size_t i = 0; i < positions.size(); ++i) {
        if (i < keys.size()) positions[i].keys = keys[i];
        if (i < views.size()) positions[i].view = views[i];
    }
    return positions;
}

template <typename Key>
struct Entry {
    Key key;
    std::optional<int> view;
};

// Keep position order, including repeated keys: the last matching position
// wins just as it did in the old camera mapper.
template <typename Parse>
inline auto flatten(const Positions& positions, Parse parse) {
    using Key = typename decltype(parse(std::string_view{}))::value_type;
    std::vector<Entry<Key>> result;
    for (const auto& position : positions)
        for (auto& key : parse(position.keys)) result.push_back({std::move(key), position.view});
    return result;
}

} // namespace larecomp::camera_bindings

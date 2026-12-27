#pragma once
// The game's online version number and the single comparison every caller uses
// (game preflight, browser, pop-up, --join_server, online_tool, launcher).
// Pure: no SDK, ImGui or platform includes.
//
// Baseline 1 is the number of the first builds; a build without the property
// (or value 0) counts as baseline. Raise kGame only with an online-relevant change.
// 2: rooms of more than 16 players. The guards that keep a machine alive in such a
// room (empty gamer pool, racer list past 16, Net_NumRacers) are active in every
// build from here on; a build with number 1 crashes in a room of 17 or more, so a
// relay that sets online_version_min = 2 keeps those builds out.
// 3: votes to kick and stock physics online. Races still have at most 16 players.
//
// kGame is what this game can do. What it says to a server is Spoken(): while the server still takes the shared
// version, this game says 2 and plays by that version's limits, so it shares rooms with the games that have it.
#include <cstddef>
#include <cstdint>

#include "protocol/larecomp_net_protocol.h"

namespace larecomp::online_version {

inline constexpr uint32_t kBaseline = 1;
inline constexpr uint32_t kGame = 3;
// The version of the released games this one can share a room with.
inline constexpr uint32_t kShared = 2;

// A server's accepted range. known=false means an old relay did not answer:
// treat it as compatible (unknown), not as a mismatch.
struct Range {
    uint32_t min = 0;
    uint32_t max = 0xFFFFFFFFu;
    bool known = false;
};

enum class Fit { kUnknown, kTooOld, kFits, kTooNew };

inline constexpr const char* kTooOldText =
    "Your version of LARecomp is too old for this server. Update the game, then try again.";
inline constexpr const char* kTooNewText =
    "This server hasn't been updated for your version of LARecomp yet. Try another server, or switch to Stable in the launcher.";
inline constexpr const char* kDifferentVersionLabel = "Different version";

inline constexpr uint32_t EffectiveVersion(uint32_t version) {
    return version == 0 ? kBaseline : version;
}

// The version this game speaks to a server with that range: its own only where the server takes nothing older.
// A server that does not tell its range is an old one.
inline constexpr uint32_t Spoken(const Range& range) {
    return range.known && range.min >= kGame ? kGame : kShared;
}

inline constexpr Fit Compare(uint32_t version, const Range& range) {
    if (!range.known) return Fit::kUnknown;
    const uint32_t v = EffectiveVersion(version);
    if (v < range.min) return Fit::kTooOld;
    if (v > range.max) return Fit::kTooNew;
    return Fit::kFits;
}

inline constexpr bool IsCompatible(Fit fit) {
    return fit == Fit::kFits || fit == Fit::kUnknown;
}

inline constexpr const char* Message(Fit fit) {
    if (fit == Fit::kTooOld) return kTooOldText;
    if (fit == Fit::kTooNew) return kTooNewText;
    return nullptr;
}

inline constexpr const char* Label(Fit fit) {
    return (fit == Fit::kTooOld || fit == Fit::kTooNew) ? kDifferentVersionLabel : "";
}

// Reserved SessionInfo properties (defined in the wire protocol header).
inline constexpr uint16_t kMaxSessionProps = net::kMaxSessionProps;
inline constexpr uint16_t kGameSessionPropsMax = net::kGameMaxSessionProps;
inline constexpr uint32_t kOnlineVersionPropId = net::kOnlineVersionPropId;
inline constexpr uint16_t kOnlineVersionPropSlot = net::kOnlineVersionPropSlot;
inline constexpr uint32_t kRoomMarkerPropId = net::kRoomMarkerPropId;
inline constexpr uint16_t kRoomMarkerPropSlot = net::kRoomMarkerPropSlot;
inline constexpr bool IsReservedProp(uint32_t id) { return net::IsReservedSessionPropId(id); }
inline constexpr bool IsReservedSlot(uint16_t slot) { return net::IsReservedSessionPropSlot(slot); }

template <typename Prop, size_t N, typename Count>
inline constexpr void StripReservedProps(Prop (&props)[N], Count* count) {
    const size_t cap = N < kMaxSessionProps ? N : kMaxSessionProps;
    const size_t n = *count > cap ? cap : static_cast<size_t>(*count);
    size_t out = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!IsReservedProp(props[i].id)) props[out++] = props[i];
    }
    for (size_t i = out; i < N; ++i) props[i] = Prop{};
    *count = static_cast<Count>(out);
}

}  // namespace larecomp::online_version

// Which of the two official servers AUTO picks, from what each answered when it was asked.
//
// Only the two built-in names take part: a server's own name and tags are whatever it says of itself.
// The default server is left only for one that is clearly closer, and once left it is returned to only when
// the advantage has mostly gone, so that pings that wobble do not move a player back and forth.
//
// Header only and free of the SDK, the settings and sockets: the caller asks the servers and holds the answers.
#pragma once

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <string>

#include "server_alias.h"

namespace larecomp::server_auto {

enum class Side { kUs, kEurope };

inline constexpr int kRelayPort = 443;           // the official servers' public port
inline constexpr int kLeaveDefaultByMs = 30;     // how much closer the other server has to be to leave the default
inline constexpr int kStayAwayByMs = 15;         // and to stay there once on it
inline constexpr int kFullPlayers = 4096;        // as many as a relay takes
inline constexpr int kLongestWaitMs = 1000;      // the most going online waits for the answers

inline std::string HostOf(Side side) {
    return side == Side::kEurope ? server_alias::EuropeName() : server_alias::Name();
}

inline std::string AddressOf(Side side) { return HostOf(side) + ":" + std::to_string(kRelayPort); }

struct Answer {
    bool answered = false;
    int ping_ms = -1;        // the best of the tries, -1 unknown
    bool compatible = true;  // the server takes this version of the game
    int players = 0;
};

inline bool Usable(const Answer& a) { return a.answered && a.ping_ms >= 0 && a.compatible && a.players < kFullPlayers; }

// The best of several tries; a negative one did not answer. -1 when none did.
inline int BestPing(std::initializer_list<int> tries) {
    int best = -1;
    for (int t : tries)
        if (t >= 0 && (best < 0 || t < best)) best = t;
    return best;
}

// `last` is the server AUTO picked the time before, the default when it has not picked yet.
inline Side Pick(const Answer& us, const Answer& europe, Side last) {
    const bool a = Usable(us), b = Usable(europe);
    // Neither: the default, whose refusal the game then shows as for any server.
    if (!a || !b) return b ? Side::kEurope : Side::kUs;
    const int margin = last == Side::kEurope ? kStayAwayByMs : kLeaveDefaultByMs;
    return europe.ping_ms + margin <= us.ping_ms ? Side::kEurope : Side::kUs;
}

// Whether AUTO decides the server. `chosen` is the AUTO setting when it was written down, `saved_host` is
// absent when no server is saved. AUTO only ever replaces the plain default: before there were two official
// servers that line could not express a choice between them. Any other saved server is the player's choice,
// also when it was saved after AUTO was switched on, by an older game or launcher or by hand.
inline bool Applies(std::optional<bool> chosen, const std::optional<std::string>& saved_host, int saved_port) {
    if (chosen && !*chosen) return false;
    return !saved_host || (server_alias::IsOfficial(*saved_host) && saved_port == kRelayPort);
}

// Which official server this is, if it is one. A server is known by its name alone.
inline std::optional<Side> OfficialSide(const std::string& host, int port) {
    if (port != kRelayPort) return std::nullopt;
    if (server_alias::IsOfficial(host)) return Side::kUs;
    const std::string europe = server_alias::EuropeName();
    if (!europe.empty() && server_alias::detail::SameText(host, europe)) return Side::kEurope;
    return std::nullopt;
}

// Quick Match on a server with nobody to play with: the other official server, when somebody is there. The
// move is for that one search and is not saved as the player's choice. Nothing is returned when the player
// stays: on a server of its own, in a session, with others here, or with nobody or no usable server there.
// `connected` says whether this player is among those the current server counts.
inline std::optional<Side> QuickMatchMove(std::optional<Side> current, const Answer& here, bool connected,
                                          const Answer& there, bool session_up) {
    if (!current || session_up || !here.answered) return std::nullopt;
    if (here.players - (connected ? 1 : 0) > 0) return std::nullopt;
    if (!Usable(there) || there.players <= 0) return std::nullopt;
    return *current == Side::kUs ? Side::kEurope : Side::kUs;
}

// What is left of the wait for the answers, `elapsed_ms` after they were asked for.
inline int WaitLeftMs(long long elapsed_ms) {
    return static_cast<int>(std::clamp<long long>(kLongestWaitMs - elapsed_ms, 0, kLongestWaitMs));
}

}  // namespace larecomp::server_auto

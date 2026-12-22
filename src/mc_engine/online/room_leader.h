#pragma once

#include <atomic>
#include <cstdint>

namespace larecomp::online {

// Decides when a player who joined a room has become its leader and has to list it.
//
// When a room's host leaves, the game elects another player and the others play on. The listing
// goes with the host, and the SDK does not let a player who joined as a guest announce a room. The
// positive sign is the game's own answer to "do I own this session" (sub_8227E750): false for every
// guest and while the election runs, true only for the player it elected.
// A player who started the room is not the owner for its first frames either, so that answer alone
// does not say who was a guest. The session the game creates does: its host flag is set for the
// player who starts a room and clear for one who joins.
//
// The game listens for newcomers only in sessions on the peer network. Its other kinds (no invites,
// no join in progress) are never listed by their host, so a new leader must not list them either.
class RoomLeader {
public:
    enum class Action { kNone, kAnnounce, kWithdraw };

    // The game asked for a session with these XSessionCreate flags. Any thread.
    void Created(uint32_t flags) {
        constexpr uint32_t kHost = 0x01, kPeerNetwork = 0x20;
        guest_ = (flags & kPeerNetwork) && !(flags & kHost);
    }

    // The game made its own XNetQosListen call. Its release or disable takes our listing down too.
    void Listened(uint32_t flags) {
        constexpr uint32_t kDisable = 0x02, kRelease = 0x10;
        if (flags & (kDisable | kRelease)) listed_ = false;
    }

    // One frame. kAnnounce once, when a player who joined the room has become its owner. kWithdraw
    // once, when the session we announced is gone and the game has not released the listing.
    Action Tick(bool online, bool session_up, bool owner) {
        if (!session_up) return listed_.exchange(false) ? Action::kWithdraw : Action::kNone;
        if (!online || !owner || !guest_.exchange(false)) return Action::kNone;
        listed_ = true;
        return Action::kAnnounce;
    }

private:
    std::atomic<bool> guest_{false};
    std::atomic<bool> listed_{false};
};

}  // namespace larecomp::online

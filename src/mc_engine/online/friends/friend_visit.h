// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Joining a friend who plays on the other official server: the game asks that server whether it can take the player,
// moves there, waits until the friend's session shows on it, and joins. Anything that fails puts the player back on
// the server it came from, with one sentence saying why. A join the player declines at the game's box, or that the
// game does not finish, puts them back too, without a word.
//
// Only the rules and the timing: no sockets, settings or game. friends.cpp says how things stand and does what
// comes out. One thread.
//

#include <cstdint>
#include <string>

#include "../protocol/friends_protocol.h"

namespace larecomp::friends {

class Visit {
public:
    static constexpr int64_t kAskMs = 6000;     // for the other server to answer
    static constexpr int64_t kMoveMs = 60000;   // to be online on it
    static constexpr int64_t kLookMs = 25000;   // for the friend's session to show there
    static constexpr int64_t kLookEveryMs = 3000;
    static constexpr int64_t kJoinMs = 10000;   // for the answer to the join
    static constexpr int64_t kReturnMs = 20000;
    static constexpr int64_t kEnterMs = 30000;   // for the session to come up once no box asks the player

    enum class Step { kIdle, kAsking, kMoving, kLooking, kJoining, kEntering, kReturning };
    enum class Reach { kUnknown, kFine, kDown, kFull, kOtherVersion };

    struct Facts {
        bool online = false;      // online play is on, or being switched
        bool session_up = false;  // in a room or a race with others
        bool pending = false;     // a switch or a change of server is under way
        bool on_target = false;   // the server in use is the friend's, and the game is connected to it
        bool heard = false;       // that server has answered about friends
        bool box = false;         // the game shows a message box
        uint16_t flags = 0;       // the friend's, from the server in use
        Reach reach = Reach::kUnknown;
    };

    enum class Do {
        kNothing,
        kAsk,     // ask the friend's server for its state
        kMove,    // change to it; say with Moved() whether that was taken
        kLook,    // forget what the other server said and ask about friends now
        kJoin,    // send the join
        kReturn,  // change back; say with Moved() whether that was taken
    };
    struct Out {
        Do act = Do::kNothing;
        std::string say;  // for the player; empty for nothing
    };

    Step step() const { return step_; }
    bool Busy() const { return step_ != Step::kIdle; }

    Out Start(const std::string& nick, int64_t now, const Facts& f) {
        // A join that is waiting at the game's box gives way: the server to go back to is still the first one.
        if ((Busy() && step_ != Step::kEntering) || !f.online) return {};
        if (f.session_up) return {Do::kNothing, "Leave your room first, then join " + nick + " again."};
        nick_ = nick;
        Enter(Step::kAsking, now);
        return {Do::kAsk, {}};
    }

    Out Tick(int64_t now, const Facts& f) {
        if (!Busy()) return {};
        // The player went offline: nothing is moved for them any more.
        if (!f.online) return End({});
        // Or found a session of their own before this one could be joined.
        if (f.session_up && step_ != Step::kReturning) return End({});
        switch (step_) {
        case Step::kAsking:
            if (f.reach == Reach::kFull) return End(nick_ + "'s server is full.");
            if (f.reach == Reach::kOtherVersion)
                return End(nick_ + "'s server needs another version of LARecomp. Check for an update.");
            if (f.reach == Reach::kDown || (f.reach == Reach::kUnknown && now - since_ >= kAskMs))
                return End(nick_ + "'s server is not answering.");
            if (f.reach != Reach::kFine) return {};
            Enter(Step::kMoving, now);
            return {Do::kMove, "Moving to " + nick_ + "'s server..."};
        case Step::kMoving:
            if (!moved_) return now - since_ >= kMoveMs ? End("Could not reach " + nick_ + "'s server.") : Out{Do::kMove, {}};
            if (f.pending) return now - since_ >= kMoveMs ? Back(now, "Could not reach " + nick_ + "'s server.") : Out{};
            // A server that did not answer has already been left for the one before.
            if (!f.on_target) return End("Could not reach " + nick_ + "'s server.");
            Enter(Step::kLooking, now);
            looked_ = now;
            return {Do::kLook, {}};
        case Step::kLooking:
            if (f.heard && (f.flags & kRoomOpen) && !(f.flags & kElsewhere)) {
                Enter(Step::kJoining, now);
                return {Do::kJoin, {}};
            }
            if (now - since_ >= kLookMs) {
                if (!f.heard) return Back(now, "Could not sign in on " + nick_ + "'s server.");
                if (!(f.flags & kOnline)) return Back(now, nick_ + " is no longer there.");
                return Back(now, nick_ + "'s room can't be joined now.");
            }
            if (now - looked_ >= kLookEveryMs) {
                looked_ = now;
                return {Do::kLook, {}};
            }
            return {};
        case Step::kJoining:
            return now - since_ >= kJoinMs ? Back(now, nick_ + "'s room can't be joined now.") : Out{};
        case Step::kEntering:
            // A session ends the visit above. The player may take any time at the box.
            if (f.box) since_ = now;
            return now - since_ >= kEnterMs ? Back(now, {}) : Out{};
        case Step::kReturning:
            if (moved_) return End({});
            return now - since_ >= kReturnMs ? End({}) : Out{Do::kReturn, {}};
        default: return {};
        }
    }

    // Whether the change of server asked for with kMove or kReturn was taken.
    void Moved(bool taken) { moved_ = taken; }

    // The server's answer to the join.
    Out Joined(bool ok, int64_t now) {
        if (step_ != Step::kJoining) return {};
        if (ok) {
            Enter(Step::kEntering, now);
            return {};
        }
        return Back(now, nick_ + "'s room can't be joined now.");
    }

private:
    void Enter(Step step, int64_t now) {
        step_ = step;
        since_ = now;
        moved_ = false;
    }
    Out End(std::string say) {
        step_ = Step::kIdle;
        return {Do::kNothing, std::move(say)};
    }
    Out Back(int64_t now, std::string say) {
        Enter(Step::kReturning, now);
        return {Do::kReturn, std::move(say)};
    }

    Step step_ = Step::kIdle;
    std::string nick_;
    int64_t since_ = 0, looked_ = 0;
    bool moved_ = false;
};

}  // namespace larecomp::friends

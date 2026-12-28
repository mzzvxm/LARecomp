// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The relay's side of the votes to kick: who may start one, who may vote, when
// it passes, and who is then kept out of which room. No sockets and no clock:
// the relay passes the time and the players in. The wire is
// protocol/vote_protocol.h.
//
// A room has no lasting name on the relay (it is whoever trades game data now,
// named by its lowest address), so a vote and a kick both follow the players
// that were in it. That list of players never grows: the room is the place more
// than half of them share, and once there is no such place the kick is over.
//

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../protocol/vote_protocol.h"

namespace larecomp::vote {

// What is known about who a player is. The key is the proven identity, when the
// relay checks nicks; the rest covers a relay that does not.
struct Who {
    uint64_t sid = 0;
    uint32_t ip = 0;
    bool has_key = false;
    std::array<uint8_t, 32> key{};
    std::string nick;  // normalized
};

// One and the same person, by key when both have one.
inline bool SamePerson(const Who& a, const Who& b) {
    if (a.sid == b.sid) return true;
    if (a.has_key && b.has_key) return a.key == b.key;
    return a.ip == b.ip && a.nick == b.nick;
}

struct Player {
    Who who;
    uint32_t vip = 0;
    uint32_t room = 0;
    std::string name;
    bool votes = false;  // its game can show a vote and answer it
};

struct Times {
    int64_t vote = 15'000;         // how long a vote stays open
    int64_t result = 3'000;        // how long its result is shown
    int64_t caller_wait = 120'000; // before the same player calls another
    int64_t target_wait = 300'000; // before the same room votes on the same player again
    int64_t leave = 5'000;         // for the kicked game to leave by itself
    int64_t kept_out = 15 * 60'000;
    int64_t apart = 60'000;  // the room that kicked is gone after its players were apart this long
};

constexpr size_t kPlayersMin = 3;

struct Vote {
    uint32_t id = 0;
    Player caller, target;
    int64_t ends_ms = 0;
    int64_t result_until_ms = 0;
    Phase phase = Phase::kOpen;
    std::map<uint64_t, int> voters;  // sid -> 0 not yet, 1 yes, -1 no
    std::vector<Who> people;         // everyone in the room at the start, the target aside
    int64_t next_push_ms = 0;
    uint32_t room = 0;  // where its players are now

    int Count(int choice) const {
        return int(std::count_if(voters.begin(), voters.end(), [&](const auto& v) { return v.second == choice; }));
    }
    // More than half, and never one player alone.
    int Needed() const { return std::max<int>(2, int(voters.size()) / 2 + 1); }
    Role RoleOf(uint64_t sid) const {
        if (sid == target.who.sid) return Role::kTarget;
        const auto it = voters.find(sid);
        if (it == voters.end()) return Role::kWatcher;
        return it->second > 0 ? Role::kSaidYes : it->second < 0 ? Role::kSaidNo : Role::kVoter;
    }
};

struct RoomKick {
    uint32_t id = 0;
    Player target;
    int64_t from_ms = 0, until_ms = 0;
    bool active = false;
    uint32_t room = 0;  // where that room is now; 0 = its players are not together
    int64_t together_ms = 0;               // when the room was last there
    std::vector<Who> members;              // the room when the vote passed
    std::vector<Who> newcomers;            // others who played with the target then: kept apart too, but not what makes the room
    std::vector<Who> spared;               // others behind the target's address at the time
    std::unordered_set<uint64_t> targets;  // the target's sessions connected now
    std::unordered_set<uint64_t> guarded;  // the sessions they are kept away from

    bool Is(const Who& who) const {
        if (SamePerson(who, target.who)) return true;
        // Same address under another name: the same person again, unless it was
        // somebody else in that room.
        if (who.ip != target.who.ip) return false;
        return std::none_of(spared.begin(), spared.end(), [&](const Who& w) { return SamePerson(w, who); });
    }
};

inline bool ValidRequest(const uint8_t* body, size_t len) {
    if (!len) return false;
    switch (static_cast<Ask>(body[0])) {
        case Ask::kHere: return len == sizeof(HereAsk);
        case Ask::kRoster: return len == sizeof(RosterAsk);
        case Ask::kStart: return len == sizeof(StartAsk);
        case Ask::kCast: return len == sizeof(CastAsk) && body[sizeof(CastAsk) - 1] <= 1;
    }
    return false;
}

class Book {
public:
    explicit Book(Times times = {}) : times_(times) {}

    struct Started {
        Answer answer = Answer::kGone;
        int64_t wait_ms = 0;
    };

    // `room` = everyone in the caller's room, the caller and the target included.
    Started Start(const Who& caller, uint32_t target_vip, const std::vector<Player>& room, int64_t now) {
        const Player *from = nullptr, *target = nullptr;
        for (const Player& p : room) {
            if (p.who.sid == caller.sid) from = &p;
            if (p.vip == target_vip) target = &p;
        }
        if (!from || !target || from == target) return {Answer::kGone};
        for (const Vote& v : votes_)
            for (const Player& p : room)
                if (v.target.who.sid == p.who.sid || v.voters.count(p.who.sid))
                    // The caller's own resend: the first one got through.
                    return {v.phase == Phase::kOpen && v.caller.who.sid == caller.sid &&
                                    v.target.vip == target_vip
                                ? Answer::kStarted
                                : Answer::kBusy};
        if (room.size() < kPlayersMin) return {Answer::kTooFew};
        for (const Wait& w : waits_) {
            if (now >= w.until_ms) continue;
            if (!w.against && SamePerson(w.who, caller)) return {Answer::kCallerWait, w.until_ms - now};
            // The room, not only who was in it then: a player who came in later waits too.
            if (w.against && SamePerson(w.who, target->who) &&
                std::any_of(room.begin(), room.end(), [&](const Player& p) { return Among(w.people, p.who); }))
                return {Answer::kTargetWait, w.until_ms - now};
        }
        Vote v;
        v.id = ++next_id_;
        v.caller = *from;
        v.target = *target;
        v.ends_ms = now + times_.vote;
        v.room = from->room;
        // The caller first: one vote per person, however many games they run.
        std::vector<Who> counted{from->who};
        v.voters[caller.sid] = 1;
        for (const Player& p : room) {
            if (p.who.sid == target->who.sid) continue;
            v.people.push_back(p.who);
            if (p.who.sid == caller.sid || !p.votes) continue;
            if (std::any_of(counted.begin(), counted.end(),
                            [&](const Who& w) { return w.has_key && p.who.has_key && w.key == p.who.key; }))
                continue;
            counted.push_back(p.who);
            v.voters[p.who.sid] = 0;
        }
        if (v.voters.size() < 2) return {Answer::kNoVoters};
        waits_.push_back({caller, false, now + times_.caller_wait, {}});
        votes_.push_back(std::move(v));
        return {Answer::kStarted};
    }

    // False when that player has no vote there, or already used it.
    bool Cast(uint64_t sid, uint32_t vote, bool yes, int64_t now) {
        for (Vote& v : votes_) {
            if (v.id != vote || v.phase != Phase::kOpen || now >= v.ends_ms) continue;
            const auto it = v.voters.find(sid);
            if (it == v.voters.end() || it->second != 0) return false;
            it->second = yes ? 1 : -1;
            v.next_push_ms = 0;
            return true;
        }
        return false;
    }

    // What a Tick found out.
    struct Events {
        std::vector<uint32_t> decided;  // votes that just passed or failed
        std::vector<uint32_t> active;   // kicks that just took effect: cut the links
    };

    Events Tick(const std::vector<Player>& players, int64_t now) {
        return Tick(players, now, [](uint32_t, uint32_t) { return false; });
    }
    // `linked(vip, vip)` = the two trade game data now, be it for a moment only.
    template <class Linked>
    Events Tick(const std::vector<Player>& players, int64_t now, Linked&& linked) {
        Events out;
        std::unordered_map<uint64_t, uint32_t> room_of;
        for (const Player& p : players) room_of[p.who.sid] = p.room;

        for (Vote& v : votes_) {
            if (v.phase != Phase::kOpen) continue;
            std::vector<uint64_t> sids;
            for (const auto& [sid, choice] : v.voters) sids.push_back(sid);
            v.room = MostlyIn(sids, room_of, v.room);
            // Whoever left the room has no say in it any more.
            for (auto it = v.voters.begin(); it != v.voters.end();) {
                const auto at = room_of.find(it->first);
                if (at == room_of.end() || at->second != v.room) {
                    it = v.voters.erase(it);
                    v.next_push_ms = 0;
                } else {
                    ++it;
                }
            }
            const int yes = v.Count(1), waiting = v.Count(0);
            if (yes >= v.Needed()) {
                v.phase = Phase::kPassed;
                Keep(v, players, now, linked);
            } else if (now >= v.ends_ms || yes + waiting < v.Needed()) {
                v.phase = Phase::kFailed;
                waits_.push_back({v.target.who, true, now + times_.target_wait, v.people});
            } else {
                continue;
            }
            v.result_until_ms = now + times_.result;
            v.next_push_ms = 0;
            out.decided.push_back(v.id);
        }
        std::erase_if(votes_, [&](const Vote& v) { return v.phase != Phase::kOpen && now >= v.result_until_ms; });
        std::erase_if(waits_, [&](const Wait& w) { return now >= w.until_ms; });

        for (RoomKick& k : kicks_) {
            Follow(k, players, now);
            if (!k.active && now >= k.from_ms) {
                k.active = true;
                out.active.push_back(k.id);
            }
        }
        std::erase_if(kicks_, [&](const RoomKick& k) {
            return now >= k.until_ms || now - k.together_ms > times_.apart;
        });
        return out;
    }

    // A game that just connected, before the next Tick sees it.
    void Seen(const Who& who) {
        for (RoomKick& k : kicks_)
            if (k.Is(who)) k.targets.insert(who.sid);
    }

    // The kick that keeps these two apart; `out` = which of them it keeps out.
    const RoomKick* Between(uint64_t a, uint64_t b, uint64_t* out = nullptr) const {
        for (const RoomKick& k : kicks_) {
            if (!k.active) continue;
            const bool a_out = k.targets.count(a) && k.guarded.count(b);
            if (!a_out && !(k.targets.count(b) && k.guarded.count(a))) continue;
            if (out) *out = a_out ? a : b;
            return &k;
        }
        return nullptr;
    }

    void CancelBallots() { votes_.clear(); }
    bool Idle() const { return votes_.empty() && kicks_.empty() && waits_.empty(); }
    bool HasKicks() const { return !kicks_.empty(); }
    std::vector<Vote>& votes() { return votes_; }
    const std::vector<RoomKick>& kicks() const { return kicks_; }

private:
    struct Wait {
        Who who;
        bool against = false;  // of votes against `who`, not of votes by `who`
        int64_t until_ms = 0;
        std::vector<Who> people;  // the room a wait against somebody is for
    };

    static bool Among(const std::vector<Who>& people, const Who& who) {
        return std::any_of(people.begin(), people.end(), [&](const Who& p) { return SamePerson(p, who); });
    }

    // Finds the room of a kick and whom it keeps the target away from.
    void Follow(RoomKick& k, const std::vector<Player>& players, int64_t now) {
        k.targets.clear();
        k.guarded.clear();
        for (const Player& p : players)
            if (k.Is(p.who)) k.targets.insert(p.who.sid);
        std::map<uint32_t, size_t> count;
        for (const Who& member : k.members) {
            std::set<uint32_t> rooms;  // one player, however many games they run
            for (const Player& p : players) {
                if (k.targets.count(p.who.sid) || !SamePerson(member, p.who)) continue;
                k.guarded.insert(p.who.sid);
                rooms.insert(p.room);
            }
            for (const uint32_t room : rooms) ++count[room];
        }
        for (const Player& p : players)
            if (!k.targets.count(p.who.sid) && Among(k.newcomers, p.who)) k.guarded.insert(p.who.sid);
        k.room = 0;
        for (const auto& [room, n] : count)
            if (n * 2 > k.members.size()) k.room = room;
        if (!k.room) return;
        k.together_ms = now;
        // Whoever joined them is of the room too, or the target would come back in through that
        // player. Not where the target already plays: there it was the others who came.
        if (std::any_of(players.begin(), players.end(),
                        [&](const Player& p) { return p.room == k.room && k.targets.count(p.who.sid); }))
            return;
        for (const Player& p : players)
            if (p.room == k.room) k.guarded.insert(p.who.sid);
    }

    // The room most of `sids` are in; on a tie the one they were in, then the lowest.
    static uint32_t MostlyIn(const std::vector<uint64_t>& sids, const std::unordered_map<uint64_t, uint32_t>& room_of,
                             uint32_t before) {
        std::map<uint32_t, int> count;
        for (const uint64_t sid : sids)
            if (const auto it = room_of.find(sid); it != room_of.end()) ++count[it->second];
        uint32_t best = 0;
        int most = 0;
        for (const auto& [room, n] : count)
            if (n > most || (n == most && room == before)) best = room, most = n;
        return best;
    }

    template <class Linked>
    void Keep(const Vote& v, const std::vector<Player>& players, int64_t now, Linked& linked) {
        std::erase_if(kicks_, [&](const RoomKick& k) {  // the same room kicking the same player again
            return SamePerson(k.target.who, v.target.who) &&
                   std::any_of(v.people.begin(), v.people.end(), [&](const Who& w) { return Among(k.members, w); });
        });
        RoomKick k;
        k.id = v.id;
        k.target = v.target;
        k.room = v.room;
        k.from_ms = now + times_.leave;
        k.until_ms = now + times_.kept_out;
        k.together_ms = now;
        for (const Player& p : players) {
            if (p.room != v.room || SamePerson(p.who, v.target.who)) continue;
            if (!Among(k.members, p.who)) k.members.push_back(p.who);
            if (p.who.ip == v.target.who.ip) k.spared.push_back(p.who);
        }
        for (const Player& p : players) {
            if (p.room == v.room || SamePerson(p.who, v.target.who) || !linked(p.vip, v.target.vip)) continue;
            k.newcomers.push_back(p.who);
            if (p.who.ip == v.target.who.ip) k.spared.push_back(p.who);
        }
        kicks_.push_back(std::move(k));
    }

    Times times_;
    uint32_t next_id_ = 0;
    std::vector<Vote> votes_;
    std::vector<RoomKick> kicks_;
    std::vector<Wait> waits_;

public:
    // Ids start here, so a restarted relay does not repeat the ones games remember.
    void Seed(uint32_t seed) { next_id_ = seed; }
};

}  // namespace larecomp::vote

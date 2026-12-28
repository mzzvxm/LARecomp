// SPDX-License-Identifier: GPL-3.0-only
// The rules of the votes to kick (vote_kick.h), without a relay or a network.
#include "vote_kick.h"

#include <algorithm>
#include <cstdio>

using namespace larecomp::vote;

static int g_failures = 0;
static void Check(bool ok, const char* what) {
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what);
}

static Player Make(uint64_t n, uint32_t room = 1) {
    Player p;
    p.who.sid = n;
    p.who.ip = uint32_t(100 + n);
    p.who.has_key = true;
    p.who.key.fill(uint8_t(n));
    p.who.nick = "p" + std::to_string(n);
    p.vip = uint32_t(n);
    p.room = room;
    p.name = "P" + std::to_string(n);
    p.votes = true;
    return p;
}

static std::vector<Player> Room(uint64_t from, uint64_t to, uint32_t room = 1) {
    std::vector<Player> out;
    for (uint64_t n = from; n <= to; ++n) out.push_back(Make(n, room));
    return out;
}

static std::vector<Player> Without(std::vector<Player> room, uint64_t sid) {
    std::erase_if(room, [&](const Player& p) { return p.who.sid == sid; });
    return room;
}

static void StartRules() {
    Book b;
    auto two = Room(1, 2);
    Check(b.Start(two[0].who, 2, two, 0).answer == Answer::kTooFew, "two players cannot vote");
    auto room = Room(1, 5);
    Check(b.Start(room[0].who, 1, room, 0).answer == Answer::kGone, "nobody votes on themselves");
    Check(b.Start(room[0].who, 99, room, 0).answer == Answer::kGone, "the target must be in the room");
    Check(b.Start(room[0].who, 5, room, 0).answer == Answer::kStarted, "a vote starts");
    Check(b.Start(room[0].who, 5, room, 10).answer == Answer::kStarted && b.votes().size() == 1,
          "a resent start is the same vote");
    Check(b.Start(room[1].who, 4, room, 10).answer == Answer::kBusy, "one vote per room");
    const auto other = Room(11, 14, 11);
    Check(b.Start(other[0].who, 12, other, 10).answer == Answer::kStarted, "another room votes on its own");
}

// Games from before the votes: they neither show one nor answer it.
static void OldGames() {
    auto room = Room(1, 6);
    room[2].votes = room[3].votes = room[4].votes = false;
    Book b;
    Check(b.Start(room[0].who, 6, room, 0).answer == Answer::kStarted, "a vote among old games starts");
    const uint32_t id = b.votes()[0].id;
    Check(b.votes()[0].voters.size() == 2 && b.votes()[0].Needed() == 2 && b.votes()[0].RoleOf(3) == Role::kWatcher,
          "only the games that can vote count");
    b.Cast(2, id, true, 1);
    Check(b.Tick(room, 1).decided.size() == 1 && b.kicks().size() == 1, "and they can pass it");
    b.Tick(room, 6000);
    Check(b.Between(6, 3) != nullptr, "the player is kept away from the old games too");

    Book alone;
    room[1].votes = false;
    Check(alone.Start(room[0].who, 6, room, 0).answer == Answer::kNoVoters && alone.votes().empty(),
          "nobody else can vote: no vote");
    Check(alone.Start(room[0].who, 6, room, 0).answer == Answer::kNoVoters, "and no wait for it");
    room[5].votes = false;
    room[1].votes = true;
    Check(alone.Start(room[0].who, 6, room, 0).answer == Answer::kStarted, "an old game can be voted out");
}

static void LateCaller() {
    Book b;
    auto room = Room(1, 4);
    b.Start(room[0].who, 4, room, 0);
    b.Tick(room, 15'000);
    room.push_back(Make(9));
    b.Tick(room, 19'000);
    Check(b.Start(room[4].who, 4, room, 19'000).answer == Answer::kTargetWait,
          "a player who came in after a failed vote waits as well");
    Check(b.Start(room[4].who, 2, room, 19'000).answer == Answer::kStarted, "but may call one on another player");
    b.Tick(room, 34'000);
    b.Tick(room, 38'000);
    auto elsewhere = Room(21, 23, 21);
    elsewhere.push_back(Make(4, 21));
    Check(b.Start(elsewhere[0].who, 4, elsewhere, 38'000).answer == Answer::kStarted, "another room has its own say");
}

// Somebody who came in just before the vote passed is not of the room yet, but plays with the kicked one.
static void Newcomer() {
    Book b;
    auto room = Room(1, 4);
    room.push_back(Make(9, 9));
    room.push_back(Make(10, 10));  // plays with 1 for a moment, not with 4
    b.Start(room[0].who, 4, Room(1, 4), 0);
    b.Cast(2, b.votes()[0].id, true, 0);
    b.Tick(room, 0);
    b.Tick(room, 6000);
    Check(!b.Between(4, 10), "whoever only knocked on that room may play with the kicked one");
    Check(!b.Between(4, 9) && b.kicks()[0].members.size() == 3, "an unsettled visitor is outside the voting room");
}

// The room that kicked breaks up, and its players meet the kicked one elsewhere.
static void RoomBreaksUp() {
    Book b;
    auto room = Room(1, 5);
    b.Start(room[0].who, 5, room, 0);
    b.Cast(2, b.votes()[0].id, true, 0);
    b.Cast(3, b.votes()[0].id, true, 0);
    b.Tick(room, 0);
    b.Tick(room, 5000);
    // 5 plays with 11, 12 and 13 now; 1 comes in, 2 to 4 are gone.
    auto met = Room(11, 13, 5);
    met.push_back(Make(5, 5));
    met.push_back(Make(1, 5));
    b.Tick(met, 20'000);
    Check(!b.Between(5, 11) && !b.Between(5, 12) && !b.Between(5, 13), "one of them coming in shuts nobody out of a room");
    b.Tick(met, 66'000);
    Check(!b.Between(5, 1) && b.kicks().empty(), "a room that is gone keeps nobody out");

    // Most of them come in together: the kicked player still keeps the others of that room.
    Book c;
    c.Start(room[0].who, 5, room, 0);
    c.Cast(2, c.votes()[0].id, true, 0);
    c.Cast(3, c.votes()[0].id, true, 0);
    c.Tick(room, 0);
    c.Tick(room, 5000);
    met.push_back(Make(2, 5));
    met.push_back(Make(3, 5));
    c.Tick(met, 20'000);
    c.Tick(met, 200'000);
    Check(!c.Between(5, 11) && c.Between(5, 1) && c.Between(5, 3), "nor do all of them");
}

static void PassAndFail() {
    Book b;
    const auto room = Room(1, 6);  // five may vote: three pass it
    b.Start(room[0].who, 6, room, 0);
    const uint32_t id = b.votes()[0].id;
    Check(b.votes()[0].Needed() == 3 && b.votes()[0].Count(1) == 1, "the caller already said yes");
    Check(b.votes()[0].RoleOf(6) == Role::kTarget && b.votes()[0].RoleOf(2) == Role::kVoter &&
              b.votes()[0].RoleOf(77) == Role::kWatcher, "roles");
    Check(!b.Cast(6, id, false, 100), "the target has no vote");
    Check(!b.Cast(1, id, true, 100), "nobody votes twice");
    Check(!b.Cast(77, id, true, 100), "a stranger has no vote");
    Check(!b.Cast(2, id + 1, true, 100), "a vote that is not there");
    Check(b.Cast(2, id, true, 100), "a yes counts");
    Check(b.Tick(room, 100).decided.empty(), "two of five is not enough");
    Check(b.Cast(3, id, true, 200) && b.Tick(room, 200).decided.size() == 1, "three of five passes at once");
    Check(b.votes()[0].phase == Phase::kPassed && b.kicks().size() == 1, "and keeps the player out");
    Check(!b.Cast(4, id, false, 300), "a decided vote takes no more votes");
    b.Tick(room, 5000);
    Check(b.votes().empty(), "the result goes away");

    Book f;
    f.Start(room[0].who, 6, room, 0);
    const uint32_t fid = f.votes()[0].id;
    f.Cast(2, fid, false, 1);
    f.Cast(3, fid, false, 1);
    Check(f.Tick(room, 1).decided.empty(), "two noes still leave a way to pass");
    f.Cast(4, fid, false, 1);
    Check(f.Tick(room, 1).decided.size() == 1 && f.votes()[0].phase == Phase::kFailed && f.kicks().empty(),
          "three noes of five fail it at once");
    f.Tick(room, 4000);
    Check(f.Start(room[0].who, 5, room, 5000).answer == Answer::kCallerWait, "a caller waits");
    Check(f.Start(room[1].who, 6, room, 5000).answer == Answer::kTargetWait, "the same target is left alone a while");
    Check(f.Start(room[1].who, 5, room, 5000).answer == Answer::kStarted, "another target may be voted on");
    f.Tick(room, 21'000);
    f.Tick(room, 25'000);
    Check(f.votes().empty(), "a vote runs out");
    Check(f.Start(room[0].who, 6, room, 400'000).answer == Answer::kStarted, "the waits end");

    Book t;
    t.Start(room[0].who, 6, room, 0);
    Check(t.Tick(room, 14'999).decided.empty() && t.Tick(room, 15'000).decided.size() == 1 &&
              t.votes()[0].phase == Phase::kFailed, "silence is not a yes");
}

static void Leaving() {
    Book b;
    auto room = Room(1, 4);
    b.Start(room[0].who, 4, room, 0);
    room = Without(Without(room, 2), 3);
    Check(b.Tick(room, 10).decided.size() == 1 && b.votes()[0].phase == Phase::kFailed && b.kicks().empty(),
          "one player left alone kicks nobody");

    Book c;
    const auto six = Room(1, 6);
    c.Start(six[0].who, 6, six, 0);
    c.Cast(2, c.votes()[0].id, true, 1);
    c.Tick(six, 1);
    auto away = six;
    away[5].room = 8;
    c.Cast(3, c.votes()[0].id, true, 2);
    c.Tick(away, 2);
    Check(c.votes().empty() && c.kicks().empty(), "leaving ends the ballot before a decision");
    Book merged;
    auto other = Room(7, 9, 7);
    merged.Start(six.front().who, 6, six, 0);
    merged.Start(other.front().who, 9, other, 0);
    merged.Tick(Room(1, 9), 1);
    Check(merged.votes().size() == 1 && merged.votes().front().target.vip == 6, "one ballot after a merge");
}

static void KeepingOut() {
    Book b;
    auto room = Room(1, 4);
    b.Start(room[0].who, 4, room, 0);
    b.Cast(2, b.votes()[0].id, true, 0);
    b.Tick(room, 0);
    Check(b.Between(4, 1) == nullptr, "the kicked game gets a moment to leave");
    Check(b.Tick(room, 5000).active.size() == 1, "then it is cut off");
    uint64_t out = 0;
    Check(b.Between(1, 4, &out) && out == 4 && b.Between(4, 1, &out) && out == 4, "both ways");
    Check(!b.Between(1, 2), "the others still talk");

    auto away = room;
    away[3].room = 4;
    auto more = away;
    more.push_back(Make(9, 1));
    b.Tick(more, 6000);
    Check(b.Between(9, 4) != nullptr, "whoever joins the room is kept apart too");
    more.push_back(Make(8, 8));
    b.Tick(more, 7000);
    Check(!b.Between(8, 4), "another room is open to them");

    // Back with a new game, a new session id: same key.
    Player again = Make(4, 40);
    again.who.sid = 400;
    again.who.ip = 999;
    b.Seen(again.who);
    Check(b.Between(400, 1) != nullptr, "a restarted game is the same person");
    // A new name from the same address.
    Player alias = Make(50, 50);
    alias.who.ip = room[3].who.ip;
    b.Seen(alias.who);
    Check(b.Between(50, 1) != nullptr, "a new name from the same address does not get around it");

    // The room's lowest address leaves: the room is named anew, the kick stays.
    auto moved = Without(more, 1);
    for (Player& p : moved)
        if (p.room == 1) p.room = 2;
    b.Tick(moved, 8000);
    Check(b.Between(2, 4) != nullptr, "the kick follows the room");
    // One of the two that are left moves on for a moment.
    auto split = moved;
    for (Player& p : split)
        if (p.who.sid == 3) p.room = 3;
    b.Tick(split, 9000);
    Check(!b.Between(3, 4) && !b.Between(2, 4), "no guard without a room majority");
    b.Tick(moved, 60'000);
    b.Tick(moved, 15 * 60'000 - 1);
    Check(b.Between(2, 4) && b.Between(3, 4) && b.Between(9, 4), "for fifteen minutes");
    b.Tick(moved, 15 * 60'000);
    Check(!b.Between(2, 4) && b.kicks().empty(), "and no longer");
}

static void SameAddress() {
    // Three games behind one address, as in one house: only the voted one goes.
    Book b;
    auto room = Room(1, 4);
    for (Player& p : room) p.who.ip = 7;
    b.Start(room[0].who, 4, room, 0);
    b.Cast(2, b.votes()[0].id, true, 0);
    b.Tick(room, 0);
    b.Tick(room, 5000);
    Check(b.Between(4, 1) && b.Between(4, 3) && !b.Between(2, 1) && !b.Between(3, 1), "one address, one player out");

    Book shared;
    shared.Start(room.front().who, 4, room, 0);
    shared.Cast(2, shared.votes().front().id, true, 0);
    auto online = room;
    online.push_back(Make(5, 5));
    online.back().who.ip = 7;
    shared.Tick(online, 0);
    online.push_back(Make(6, 6));
    online.back().who.ip = 7;
    shared.Tick(online, 5000);
    Check(!shared.Between(5, 1) && shared.Between(6, 1) && shared.Between(4, 1),
          "spare players who were already online");

    // One person with two games has one vote.
    Book c;
    auto twin = Room(1, 5);
    twin[1].who.key = twin[0].who.key;
    c.Start(twin[0].who, 5, twin, 0);
    Check(c.votes()[0].voters.size() == 3 && !c.Cast(2, c.votes()[0].id, true, 0), "one vote per identity");

    {
        // The caller's other game, listed before the one that calls.
        Book again;
        auto twins = Room(1, 5);
        twins[0].who.key = twins[1].who.key;
        again.Start(twins[1].who, 5, twins, 0);
        Check(again.votes()[0].voters.size() == 3 && !again.votes()[0].voters.count(1),
              "a caller with two games has one vote");
    }
    // Without keys: address and nick.
    Who a, d;
    a.sid = 1, d.sid = 2, a.ip = d.ip = 5, a.nick = d.nick = "x";
    Check(SamePerson(a, d), "same address and nick");
    d.nick = "y";
    Check(!SamePerson(a, d), "same address, another nick");
}

int main() {
    StartRules();
    OldGames();
    LateCaller();
    RoomBreaksUp();
    Newcomer();
    PassAndFail();
    Leaving();
    KeepingOut();
    SameAddress();
    if (!g_failures) std::puts("vote_kick_test: all passed");
    return g_failures ? 1 : 0;
}

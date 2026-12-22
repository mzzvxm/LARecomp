// Who lists a room as players leave it. Each player is a RoomLeader over a model of the SDK: a
// player is listed by its own entry, a room it hosts is listed from the start, and a guest's entry
// only appears after it is announced. No game, no SDK, no network.
#include "room_leader.h"

#include <cstdint>
#include <cstdio>
#include <set>
#include <vector>

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
}

struct Room {
    struct Player {
        larecomp::online::RoomLeader rule;
        bool inside = false;
    };
    std::vector<Player> players = std::vector<Player>(4);
    std::set<int> listed;
    int owner = -1;
    int announces = 0;
    int withdraws = 0;

    void Host(int p) {
        players[p].inside = true;
        owner = p;
        players[p].rule.Created(0x21);
        listed.insert(p);
    }
    void Join(int p) {
        players[p].inside = true;
        players[p].rule.Created(0x20);
    }
    // Exit Match: the leaver releases its own listing. The game elects nobody yet.
    void Leave(int p) {
        players[p].inside = false;
        players[p].rule.Listened(0x10);
        listed.erase(p);
        if (owner == p) owner = -1;
    }
    void Elect(int p) { owner = p; }
    void Run(int frames = 3, bool online = true) {
        for (int f = 0; f < frames; ++f)
            for (int i = 0; i < 4; ++i)
            {
                using Action = larecomp::online::RoomLeader::Action;
                const Action action = players[i].rule.Tick(online, players[i].inside, owner == i);
                if (action == Action::kAnnounce) {
                    listed.insert(i);
                    ++announces;
                } else if (action == Action::kWithdraw) {
                    listed.erase(i);
                    ++withdraws;
                }
            }
    }
};

}  // namespace

int main() {
    {
        Room room;
        room.Host(0);
        room.Run();
        room.Join(1);
        room.Join(2);
        room.Run();
        Check(room.listed == std::set<int>{0} && room.announces == 0, "only the host is listed while it is there");
        room.Leave(0);
        room.Run();
        Check(room.listed.empty() && room.announces == 0, "nobody is listed while the election runs");
        room.Elect(2);
        room.Run();
        Check(room.listed == std::set<int>{2}, "exactly the new leader is listed");
        Check(room.announces == 1, "the new leader announces once");
        room.Leave(2);
        room.Elect(1);
        room.Run();
        Check(room.listed == std::set<int>{1} && room.announces == 2, "a leader who leaves hands the listing on");
    }
    {
        Room room;
        room.Host(0);
        room.Join(1);
        room.Run();
        room.Leave(0);
        room.Elect(1);
        room.Run(3, false);
        Check(room.announces == 0, "nothing is announced with online off");
        room.Run();
        Check(room.listed == std::set<int>{1} && room.announces == 1, "the leader is listed once online is back");
        room.Leave(1);
        room.Run();
        room.Host(1);
        room.Run();
        Check(room.announces == 1, "hosting a new room afterwards is left to the game");
    }
    {
        // The game's own start of a room: the session is up for some frames before the owner test
        // turns true.
        Room room;
        room.players[0].inside = true;
        room.players[0].rule.Created(0x21);
        room.Run(5);
        room.owner = 0;
        room.Run();
        Check(room.announces == 0, "a player who started the room never announces");
    }
    {
        Room room;
        room.Host(0);
        room.Join(1);
        room.Leave(0);
        room.Elect(1);
        room.Run(1);
        Check(room.listed == std::set<int>{1} && room.announces == 1, "a guest elected on its first frame is listed");
    }
    {
        using Action = larecomp::online::RoomLeader::Action;
        larecomp::online::RoomLeader rule;
        rule.Created(0x20);
        rule.Created(0x21);
        Check(rule.Tick(true, true, true) == Action::kNone, "starting a room after a failed join does not announce");
        // The sessions the game never lists: hosted 0x707, joined 0x706, also after an earlier room.
        for (const uint32_t flags : {0x706u, 0x707u, 0u}) {
            rule.Created(0x20);
            rule.Created(flags);
            Check(rule.Tick(true, true, true) == Action::kNone, "an unlisted session kind never announces");
        }
    }
    {
        Room room;
        room.Host(0);
        room.Join(1);
        room.Leave(0);
        room.Elect(1);
        room.Run();
        room.players[1].inside = false;  // the session drops with no release from the game
        room.Run();
        Check(room.listed.empty() && room.withdraws == 1, "a dropped session is withdrawn exactly once");
    }
    {
        Room room;
        room.Host(0);
        room.Join(1);
        room.Leave(0);
        room.Elect(1);
        room.Run();
        room.players[1].rule.Listened(0x09);  // the game's own enable does not count as a release
        room.Leave(1);
        room.Run();
        Check(room.withdraws == 0, "the game's own release means no second one");
    }
    if (failures) return 1;
    std::puts("room leader: ok");
    return 0;
}

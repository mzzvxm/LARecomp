// Host check of the place rules (net_places.h) on a small copy of the game's tables. Build larecomp_net_places_test
// and run it; exit 0 = passed.
#include "net_places.h"
#include "race_ranks.h"

#include <cstdio>
#include <vector>

using namespace larecomp::net_places;

namespace {

int g_failed = 0, g_checks = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAILED: %s\n", what);
    }
}

constexpr uint32_t kNet = 0x1000, kRegistry = 0x3000, kArray = 0x3100, kLocals = 0x4000, kRooms = 0x10000,
                   kConnections = 0x20000, kObjects = 0x50000, kInfos = 0x60000;
constexpr uint64_t kMe = 0x1111;

struct Tables {
    std::vector<uint8_t> m = std::vector<uint8_t>(0x70000);
    uint32_t room = kRooms;

    void W32(uint32_t ea, uint32_t v) {
        for (int i = 0; i < 4; ++i) m[ea + i] = uint8_t(v >> (24 - 8 * i));
    }
    void W64(uint32_t ea, uint64_t v) {
        W32(ea, uint32_t(v >> 32));
        W32(ea + 4, uint32_t(v));
    }
    const uint8_t* base() const { return m.data(); }
    uint32_t Registered() const { return Load16(base(), kRegistry + 12); }
    void SetRegistered(uint32_t n) { m[kRegistry + 12] = uint8_t(n >> 8), m[kRegistry + 13] = uint8_t(n); }

    Tables() {
        W32(kNet + kNetRegistry, kRegistry);
        W32(kNet + kNetLocalGamers, kLocals);
        W32(kNet + kNetSessions, kRooms);
        W32(kNet + kNetConnections, kConnections);
        W32(kRegistry + 8, kArray);
        m[kRegistry + 15] = 31;
        W64(kLocals + kGamerHandle, kMe);
        for (uint32_t i = 0; i < kSlotCount; ++i) m[kConnections + kSlots + kSlotBytes * i + kSlotFlags] = 0xCD;
        AddMember(kMe);
        W32(room + kSessionEntries, kLocals);
    }
    void AddMember(uint64_t handle) {
        const uint32_t n = MemberCount(base(), room), info = kInfos + 112 * n;
        W64(info + kInfoHandle, handle);
        W32(room + kMembers + kMemberPointers + 4 * n, info);
        W32(room + kMembers + kMemberCount, n + 1);
    }
    void RemoveMember(uint64_t handle) {
        const uint32_t n = MemberCount(base(), room);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t at = room + kMembers + kMemberPointers;
            if (Load64(base(), MemberAt(base(), room, i) + kInfoHandle) != handle) continue;
            const uint32_t gone = MemberAt(base(), room, i);
            W64(gone + kInfoHandle, Load64(base(), MemberAt(base(), room, n - 1) + kInfoHandle));
            W32(at + 4 * (n - 1), 0);
            W32(room + kMembers + kMemberCount, n - 1);
            return;
        }
    }
    // What the game does for a remote player that has a place everywhere.
    void Place(uint64_t handle) {
        const uint32_t n = Registered(), gamer = kObjects + 288 * n;
        W64(gamer + kGamerHandle, handle);
        W32(kArray + 4 * n, gamer);
        SetRegistered(n + 1);
        for (uint32_t i = 1; i < kSlotCount; ++i) {
            const uint32_t slot = kConnections + kSlots + kSlotBytes * i;
            if (!(m[slot + kSlotFlags] & 0x80)) continue;
            m[slot + kSlotFlags] = 0x4D;
            W32(slot + kSlotGamer, gamer);
            break;
        }
        for (uint32_t i = 0; i < kEntries; ++i)
            if (Load32(base(), room + kSessionEntries + 4 * i) == 0) {
                W32(room + kSessionEntries + 4 * i, gamer);
                break;
            }
    }
    void Join(uint64_t handle) {
        AddMember(handle);
        Place(handle);
    }
    bool Place_(uint64_t h) const { return HasPlace(base(), kNet, room, h); }
    bool Admit(uint64_t h) const { return MayAdmit(base(), kNet, room, h); }
};

}  // namespace

int main() {
    {
        Tables t;
        t.AddMember(1);
        t.AddMember(2);
        Check(StillWaiting(t.base(), kNet, t.room, 1), "keep the waiting player's join data");
        Check(!StillWaiting(t.base(), kNet, t.room + kSessionBytes, 1), "another session has no such member");
        t.RemoveMember(1);
        Check(!StillWaiting(t.base(), kNet, t.room, 1), "forget a member who left");
        t.Place(2);
        Check(!StillWaiting(t.base(), kNet, t.room, 2), "forget a member who got a place");
    }
    {
        Tables t;
        for (uint32_t i = 0; i < 4; ++i) {
            const auto room = kRooms + i * kSessionBytes;
            Check(GameSession(t.base(), kNet, room + kMembers) == room, "recognize each game room");
        }
        Check(!GameSession(t.base(), kNet, kRooms + kMembers + 4), "require the exact member list");
        Check(!GameSession(t.base(), kNet, kRooms + 4 * kSessionBytes + kMembers), "no fifth session");
        Check(!GameSession(t.base(), kNet, 0x8286F458), "leave standalone lists to the game");
        t.W32(kNet + kNetSessions, 0);
        Check(!GameSession(t.base(), kNet, kRooms + kMembers), "no session table");
    }
    {
        using larecomp::race_ranks::HasRacer;
        int reads = 0;
        auto occupied = [&](int32_t i) {
            ++reads;
            return i == 0 || i == 15;
        };
        Check(!HasRacer(-1, 2, 16, occupied) && !HasRacer(16, 16, 16, occupied) &&
              !HasRacer(0x7fffffff, 2, 16, occupied) && reads == 0, "reject bad indices before lookup");
        Check(!HasRacer(0, 17, 16, occupied), "rank calculation must not walk past the array");
        Check(!HasRacer(2, 2, 16, occupied), "a slot never filled has no racer");
        Check(!HasRacer(1, 2, 16, occupied), "a cleared slot inside the count has no racer");
        Check(HasRacer(15, 15, 16, occupied), "a departed racer can still own the last slot");
        Check(HasRacer(0, 16, 16, occupied), "a full race keeps its first racer");
    }
    {
        Tables t;
        Check(t.Place_(kMe), "the local player always has a place");
        for (uint64_t h = 1; h <= 30; ++h) {
            Check(t.Admit(h) && t.Place_(h), "each of 30 remote players fits");
            t.Join(h);
        }
        Check(!t.Admit(99) && !t.Place_(99), "no 31st remote player");
        Check(t.Place_(7) && t.Admit(7), "a player already in the room keeps its place");
        Check(Waiting(t.base(), t.room) == 0, "nobody waits in a full room");
    }
    {
        // The crash of 28/12: 30 remote racers, four leave during the race, one player comes.
        Tables t;
        for (uint64_t h = 1; h <= 30; ++h) t.Join(h);
        for (uint64_t h = 1; h <= 4; ++h) t.RemoveMember(h);
        Check(MemberCount(t.base(), t.room) == 27, "the member list has 27 players");
        Check(FreeEntries(t.base(), t.room) == 0 && FreeSlots(t.base(), kNet) == 0, "every place is still held");
        Check(!t.Admit(99), "the host refuses a new player");
        Check(t.Admit(3), "a racer who dropped may come back to its own place");
        t.AddMember(99);  // an older host let it in
        Check(!t.Place_(99), "a member without a place is not added");
        Check(Waiting(t.base(), t.room) == 1, "it waits");

        // The race is over: player 2's places come back.
        const uint32_t gamer = FindRemote(t.base(), kNet, 2);
        Check(gamer != 0 && HasSlot(t.base(), kNet, gamer), "the racer who left was found with its slot");
        for (uint32_t i = 0; i < kEntries; ++i)
            if (Load32(t.base(), t.room + kSessionEntries + 4 * i) == gamer) t.W32(t.room + kSessionEntries + 4 * i, 0);
        Check(!t.Place_(99), "an entry alone is not a place");
        for (uint32_t i = 1; i < kSlotCount; ++i) {
            const uint32_t slot = kConnections + kSlots + kSlotBytes * i;
            if (Load32(t.base(), slot + kSlotGamer) == gamer) t.W32(slot + kSlotGamer, 0), t.m[slot + kSlotFlags] = 0xCD;
        }
        Check(t.Place_(99), "entry, object and slot are a place");
        Check(!t.Admit(100), "the place belongs to the member who waits");
        t.Place(99);
        Check(Waiting(t.base(), t.room) == 0, "it has its place");
    }
    {
        Tables t;
        for (uint64_t h = 1; h <= 5; ++h) t.Join(h);
        t.SetRegistered(31);
        Check(!t.Place_(99) && !t.Admit(99), "no gamer object left: no place");
        t.SetRegistered(5);
        t.W32(kNet + kNetConnections, 0);
        Check(!t.Place_(99), "no connection table: no place");
    }
    {
        // Known through another session of the game: needs an entry only.
        Tables t;
        for (uint64_t h = 1; h <= 30; ++h) t.Join(h);
        t.room = kRooms + kSessionBytes;
        Check(t.Admit(5), "the host can reuse a connection from another session");
        Check(!t.Admit(99), "the host still needs a connection for a new player");
        Check(t.Place_(5), "a player of the other session fits in the new one");
        Check(!t.Place_(99), "an unknown one does not");
        t.SetRegistered(31);
        Check(t.Admit(5), "the host can reuse both a connection and a registered gamer");
        t.W32(kConnections + kSlots + 5 * kSlotBytes + kSlotGamer, 0);
        Check(!t.Admit(5), "a known gamer without a connection still needs one");
        t.m[kConnections + kSlots + 5 * kSlotBytes + kSlotFlags] = 0xCD;
        Check(t.Admit(5), "a known gamer can take the last connection");
        t.AddMember(99);
        Check(!t.Admit(5), "a waiting member keeps priority for the last connection");
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}

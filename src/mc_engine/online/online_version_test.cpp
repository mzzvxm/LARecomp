// Host check of the pure online version header (online_version.h).
// Build larecomp_online_version_test and run it; exit 0 = passed.
#include "online_speak.h"
#include "vote_kick/vote_session.h"
#include "online_version.h"

#include <cstdio>
#include <string>

namespace {
using namespace larecomp::online_version;
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", what);
    }
}
struct P {
    uint32_t id;
    uint32_t value;
};
}  // namespace

int main() {
    Check(kBaseline == 1 && kGame == 3, "baseline is 1, the game sends 3");
    Check(EffectiveVersion(0) == kBaseline && EffectiveVersion(7) == 7, "missing number counts as baseline");
    const Range unknown{};
    Check(!unknown.known && Compare(1, unknown) == Fit::kUnknown && IsCompatible(Fit::kUnknown),
          "unknown range is compatible");
    Check(!Message(Fit::kUnknown) && !Message(Fit::kFits) && Label(Fit::kUnknown)[0] == 0 &&
              Label(Fit::kFits)[0] == 0,
          "unknown and fitting have no message or label");
    const Range exact{1, 1, true};
    Check(Compare(1, exact) == Fit::kFits && Compare(0, exact) == Fit::kFits &&
              IsCompatible(Fit::kFits),
          "baseline and an absent number fit a 1..1 range");
    const Range old{2, 4, true};
    Check(Compare(1, old) == Fit::kTooOld && Compare(0, old) == Fit::kTooOld &&
              Compare(2, old) == Fit::kFits && Compare(4, old) == Fit::kFits &&
              Compare(5, old) == Fit::kTooNew,
          "range boundaries: below min too old, above max too new");
    Check(std::string(kTooOldText) ==
              "Your version of LARecomp is too old for this server. Update the game, then try again.",
          "player-facing too-old sentence");
    Check(std::string(kTooNewText) ==
              "This server hasn't been updated for your version of LARecomp yet. Try another server, or switch to Stable in the launcher.",
          "player-facing too-new sentence");
    Check(std::string(kDifferentVersionLabel) == "Different version", "server list label");
    Check(std::string(Message(Fit::kTooOld)) == kTooOldText &&
              std::string(Message(Fit::kTooNew)) == kTooNewText &&
              std::string(Label(Fit::kTooOld)) == "Different version" &&
              std::string(Label(Fit::kTooNew)) == "Different version",
          "message and label helpers");
    Check(kMaxSessionProps == 40 && kGameSessionPropsMax == 38 &&
              kOnlineVersionPropSlot == 38 && kRoomMarkerPropSlot == 39 &&
              kOnlineVersionPropId == 0x1C415256u && kRoomMarkerPropId == 0x1C41524Du &&
              (kOnlineVersionPropId >> 28) == 1 && (kRoomMarkerPropId >> 28) == 1,
          "38 game properties then the online version and room marker slots");
    Check(IsReservedProp(kOnlineVersionPropId) && IsReservedProp(kRoomMarkerPropId) &&
              !IsReservedProp(0x1234) && IsReservedSlot(38) && IsReservedSlot(39) &&
              !IsReservedSlot(0) && !IsReservedSlot(37),
          "reserved property ids and slots");
    P props[5] = {{7, 70}, {kOnlineVersionPropId, kGame}, {8, 80}, {kRoomMarkerPropId, 3}, {9, 90}};
    uint16_t count = 5;
    StripReservedProps(props, &count);
    Check(count == 3 && props[0].id == 7 && props[1].id == 8 && props[2].id == 9 &&
              props[3].id == 0 && props[3].value == 0 && props[4].id == 0 && props[4].value == 0,
          "reserved properties are stripped in order and the tail cleared");
    P too_many[42] = {};
    for (uint32_t i = 0; i < 42; ++i) too_many[i].id = i;
    uint16_t big = 42;
    StripReservedProps(too_many, &big);
    Check(big == 40, "a count above 40 is clamped to the protocol's 40 props");
    // What is said to a server: this version only where the server takes nothing older.
    Check(kShared == 2 && Spoken(unknown) == 2 && Spoken(Range{1, 1, true}) == 2 && Spoken(Range{2, 2, true}) == 2 &&
              Spoken(Range{2, 0xFFFFFFFFu, true}) == 2 && Spoken(Range{2, 3, true}) == 2 &&
              Spoken(Range{3, 3, true}) == 3 && Spoken(Range{4, 5, true}) == 3 && Spoken(Range{3, 9, false}) == 2,
          "2 until the server takes nothing older than 3; 2 to a server that does not say");

    {
        larecomp::vote_kick::Session rooms;
        larecomp::vote_kick::RoomAction leave, call;
        auto previous = rooms.Generation();
        rooms.ConnectionChanged();
        Check(!rooms.Current() && rooms.Generation() != previous, "server notices outside a room belong to one connection");
        rooms.Room(true, 1);
        auto id = rooms.Current();
        using larecomp::vote::Reason;
        larecomp::vote_kick::Session fresh;
        fresh.Room(true, 0, 1000);
        fresh.Room(true, 0, 2000);
        Check(!fresh.AcceptNotice(Reason::kVotedOut, 1, 30999) && fresh.AcceptNotice(Reason::kVotedOut, 2, 31000),
              "a room can first vote someone out after thirty seconds");
        Check(!fresh.AcceptNotice(Reason::kVotedOut, 1, 31100), "a repeat cannot cross the settling deadline");
        fresh.Room(false, 0, 31200);
        fresh.Room(true, 0, 31500);
        Check(fresh.AcceptNotice(Reason::kVotedOut, 3, 31600), "a short drop of the session inside one room does not start the thirty seconds again");
        Check(!fresh.AcceptNotice(Reason::kVotedOut, 1, 31700), "and an ignored notice stays ignored after it");
        fresh.Room(false, 0, 32000);
        fresh.Room(true, 1, 33000);
        Check(!fresh.AcceptNotice(Reason::kVotedOut, 1, 33001) && !fresh.AcceptNotice(Reason::kVotedOut, 1, 37000),
              "old leave notices and repeats are ignored on rejoin");
        Check(fresh.AcceptNotice(Reason::kRelayKick, 1, 33000) && fresh.AcceptNotice(Reason::kRelayBan, 1, 33000),
              "operator notices need no settling time");
        leave.Queue(id, 3);
        call.Queue(id, 77);
        rooms.Room(true, 1);
        Check(rooms.Current() == id && call.Take(id) == 77 && !call.Take(id), "one action per request");
        rooms.Room(false, 1);
        Check(!rooms.Current(), "no active ballot outside a room");
        rooms.Room(true, 1);
        Check(rooms.Current() != id && !leave.Take(rooms.Current()), "a quick rejoin drops a queued leave");
        call.Queue(rooms.Current(), 88);
        rooms.ConnectionChanged();
        Check(!call.Take(rooms.Current()), "a reconnect drops a queued vote");
        VersionLookup lookup;
        const auto delayed = lookup.Begin(1, "a:1");
        lookup.Begin(0, {});  // cached B
        lookup.Complete(delayed, {2, 2, true});
        Check(!lookup.answer, "a delayed answer cannot replace a cache hit");
        const auto again = lookup.Begin(3, "a:1");
        lookup.Complete(again, {3, 3, true});
        lookup.Complete(delayed, {2, 2, true});
        Check(lookup.answer && Spoken(*lookup.answer) == 3, "return to A accepts only the new result");
        VersionChoice choice;
        Check(choice.Version() == 2, "no server asked yet: the shared version");
        Check(choice.Take("a:1", Range{2, 2, true}, false) && choice.Version() == 2, "a first answer is a choice");
        Check(!choice.Take("a:1", Range{2, 2, true}, false) && !choice.Take("a:1", Range{}, false),
              "the same answer, or none, changes nothing");
        Check(!choice.Take("a:1", Range{2, 3, true}, false) && choice.Version() == 2,
              "a server that still takes 2 keeps the choice");
        Check(!choice.Take("b:1", Range{3, 3, true}, true) && choice.Version() == 2, "nothing changes in a session");
        Check(choice.Take("b:1", Range{3, 3, true}, false) && choice.Version() == 3, "another server chooses again");
        Check(choice.Take("a:1", Range{2, 2, true}, false) && choice.Version() == 2, "and back, without a restart");
        Check(choice.Take("a:1", Range{3, 3, true}, false) && choice.Version() == 3,
              "a server that no longer takes 2 is spoken to with 3");
        Check(choice.VotesEnabled(), "votes on a server requiring the current version");
        Check(!choice.Take("a:1", Range{2, 3, true}, true) && choice.VotesEnabled(), "no change mid-session");
        Check(choice.Take("a:1", Range{2, 3, true}, false) && choice.Version() == 2 && !choice.VotesEnabled(),
              "back to 2 without votes when the same server allows older games again");
        choice.Forget();
        Check(choice.Version() == 2, "a switch off forgets the choice");
        Check(choice.Take("c:1", Range{}, false) && choice.Version() == 2, "a server that does not say: 2");
        Check(choice.Take("c:1", Range{3, 3, true}, false) && choice.Version() == 3, "a late answer counts");
        Check(!choice.Take("c:1", Range{}, false) && choice.Version() == 3, "a lost answer after it does not");
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

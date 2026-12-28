#include "car_guard_rules.h"
#include "system_link.h"

#include <cstdio>

using namespace larecomp::car_guard;

namespace {

int g_checks = 0, g_failed = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what);
  }
}

}  // namespace

int main() {
#if !__has_include("online_speak_live.h")
    Check(!RoomReportsEnabled(), "no room reports without version negotiation");
#endif
  {
    Report r;
    Check(!r && !r.Spoken(), "an untouched car has nothing to say");
    r.AddQuiet("mod value: -16 -> -1", 1);
    r.AddQuiet("vinyls: 2 broken layers removed", 2);
    Check(bool(r) && r.count == 3, "quiet changes still count as fixed");
    Check(!r.Spoken() && r.Short().empty(), "quiet changes are told to nobody");
    Check(r.Joined() == "mod value: -16 -> -1, vinyls: 2 broken layers removed", "and are all in the log");
    r.Add("grip", "-112%", "100%");
    r.Add("grip", "36%", "100%");
    Check(r.Spoken() && r.Short() == "grip: -112% -> 100%", "an edited value is told, once per kind, without the quiet ones");
    Check(r.Joined() == "grip: -112% -> 100%, mod value: -16 -> -1, vinyls: 2 broken layers removed", "log has both");
    r.Add("rim size", "1", "12");
    r.Add("camber", "NaN", "-2.5");
    Check(r.Short() == "grip: -112% -> 100%, rim size: 1 -> 12 and 1 more", "a chat line names two");
  }
  {
    // The player's own car with layers of a vinyl mod that is gone: they are told, in words that accuse nobody.
    Report own;
    own.AddVinyls(3);
    Check(own.TellOwner() && !own.Spoken() && own.layers == 3, "own car, missing mod: the owner is told");
    Check(own.Joined() == "vinyls: 3 broken layers removed", "and the log has the count");
    const std::string text = VinylNotice(std::string(33, 'W'));
    size_t longest = 0, line = 0;
    for (char c : text) {
      line = c == '\r' ? 0 : line + 1;
      if (line > longest) longest = line;
    }
    Check(longest <= 36 && text.size() <= 127, "fits the dialog with the longest car name");
    Check(text.find("rigged") == std::string::npos && text.find("modif") == std::string::npos, "accuses nobody");

    // The same layers on another player's car: nothing for the chat.
    Report theirs;
    theirs.AddVinyls(3);
    Check(bool(theirs) && !theirs.Spoken(), "other player's car, missing mod: repaired, told to nobody");

    Report value;
    value.AddQuiet("mod value: -16 -> -1", 1);
    Check(!value.TellOwner(), "the mod value alone stays silent for the owner too");
  }
  {
    Check(CleanName("Mz_99") == "Mz_99", "a plain name is kept");
    Check(CleanName("a\nb\x01" "c\x7f") == "abc", "no newlines or control characters");
    Check(CleanName(std::string(200, 'x')).size() <= larecomp::chat::kNameMax, "cut to a chat name's length");
    Check(CleanName("\n").empty(), "nothing printable is no name");
  }
  {
    RoomLines said;
    said.Session(true, 1000);
    Check(!said.Take("A", "GT-R", false), "no incoming report with notices off");
    Check(said.Take("A", "GT-R"), "first time is said");
    Check(!said.Take("A", "GT-R"), "not again for the same player and car");
    Check(said.Take("A", "M3") && said.Take("B", "GT-R"), "another car or another player is");
    said.Session(true, 3600000);
    Check(!said.Take("A", "GT-R"), "not again an hour later in the same session");
    said.Session(false, 3605000);
    Check(!said.Take("A", "GT-R"), "a flag that dropped for a moment keeps the list");
    said.Session(false, 3611000);
    Check(said.Take("A", "GT-R"), "a new room session says it again");
    larecomp::online::RoomGeneration room;
    room.Creating(0x01, false);
    room.Ready(true);
    Check(!said.Session(true, 3611001, room.Current()), "a local session is not a new room");
    room.Creating(0x20, false);
    room.Ready(false);
    Check(!said.Session(false, 3611002, room.Current()), "wait for the session to come up");
    room.Ready(true);
    Check(said.Session(true, 3611003, room.Current()) && said.Take("A", "GT-R"), "quick room change");
    room.Ready(false);
    room.Ready(true);
    Check(!said.Session(true, 3611004, room.Current()) && !said.Take("A", "GT-R"), "same room");
    room.ServerChanged();
    Check(said.Session(true, 3611005, room.Current()) && said.Take("A", "GT-R"), "new server");

  }
  {
    Moment m;
    Check(!OwnBoxMayOpen(m), "not on a loading screen or another menu");
    m.road = true;
    Check(OwnBoxMayOpen(m), "on the road offline");
    m.in_room = true;
    Check(!OwnBoxMayOpen(m), "not on the road of an online room");
    m.road = false;
    m.garage = true;
    Check(!OwnBoxMayOpen(m), "not in the garage in a room");
    m.in_room = false;
    Check(OwnBoxMayOpen(m), "in the garage outside a room");
    m.garage = false;
    m.pause_menu = true;
    m.in_room = true;
    Check(!OwnBoxMayOpen(m), "not in the pause menu in a room");
    m.in_room = false;
    Check(OwnBoxMayOpen(m), "in the pause menu");
    m.racing = true;
    Check(!OwnBoxMayOpen(m), "not in the pause menu of a race");
    m.racing = false;
    m.timed_event = true;
    Check(!OwnBoxMayOpen(m), "not in a timed event");
    m.timed_event = false;
    m.box_up = true;
    Check(!OwnBoxMayOpen(m), "not over another message box");
  }
  std::printf("car_guard_rules_test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}

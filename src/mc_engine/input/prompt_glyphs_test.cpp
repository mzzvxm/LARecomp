// A check of the pure part of the live button prompts (prompt_glyphs.h, prompt_art.h): the slot tables, the menu / road context, which art each glyph family puts in each
// slot, the PlayStation sources and their override, the reading back of the game's own DXT5 bitmaps, and the rule that fits a replacement into the ink of the glyph it
// replaces (ink box measuring, aspect fit, the tonal scheme, the numeric check). Needs no game.
//   cmake --build <dir> --target larecomp_prompt_glyphs_test, then run it (exit 0 = passed).
// Or by hand: clang++ -std=c++20 -I src/mc_engine src/mc_engine/input/prompt_glyphs_test.cpp -o prompt_glyphs_test

#include <fstream>
#include <filesystem>
#include <limits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "prompt_glyphs.h"
#include "prompt_pictures.h"
#include "../gameplay/air_pitch.h"
#include "map_mouse_core.h"
#include "camera_prompt_core.h"

namespace {

using namespace larecomp::prompts;

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAILED line %d: %s\n", line, what);
    }
}
#define CHECK(cond) Check((cond), #cond, __LINE__)

// the default bindings of keyboard_native.cpp, as the cvars hold them
const std::map<std::string, std::string> kDefaults = {
    {"kb_ui_accept", "Return,Space"}, {"kb_ui_back", "Escape,Backspace"}, {"kb_ui_x", "X"},       {"kb_ui_y", "Y"},
    {"kb_ui_lb", "Q"},                {"kb_ui_rb", "E"},                  {"kb_ui_lt", "PageUp"}, {"kb_ui_rt", "PageDown"},
    {"kb_ui_up", "Up,W"},             {"kb_ui_down", "Down,S"},           {"kb_ui_left", "Left,A"},
    {"kb_ui_right", "Right,D"},
    {"kb_ui_start", "Return,Escape"}, {"kb_ui_select", "Tab"},            {"kb_drive_handbrake", "Space"},
    {"kb_drive_weight", "Control"},   {"kb_drive_nitro", "Shift,X,LMB"},  {"kb_drive_headlights", "H"},
    {"kb_drive_camera", "V"},         {"kb_drive_brake", "S,Down"},       {"kb_drive_gas", "W,Up"},
    {"kb_drive_map", "M"},            {"kb_drive_special", "F"},
};

std::vector<std::string> Split(const std::string& list) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= list.size()) {
        size_t comma = list.find(',', pos);
        if (comma == std::string::npos) comma = list.size();
        if (comma > pos) out.push_back(list.substr(pos, comma - pos));
        pos = comma + 1;
    }
    return out;
}

// the keyboard_native.cpp's rule: the first key of the list that has a cap, else the first key
std::string KeyOfDefaults(std::string_view cvar, const std::set<std::string>& caps) {
    const auto it = kDefaults.find(std::string(cvar));
    if (it == kDefaults.end()) return {};
    return PickKey(Split(it->second), [&](const std::string& k) { return caps.count(k) != 0; });
}

const std::set<std::string> kAllCaps = {"Return", "Space", "Escape", "Backspace", "X", "Y", "Q", "E", "PageUp", "PageDown", "Tab", "CapsLock", "Control", "Shift", "H", "V", "S", "Down", "W", "Up", "M", "Left", "Right", "A", "D"};

Art For(Family f, Context c, Slot s, bool bitmaps = true, bool files = true, const std::set<std::string>& caps = kAllCaps,
        const std::vector<std::pair<Slot, std::string>>& ov = {}) {
    return Decide(
        f, c, s, ov, [&](const std::string&) { return bitmaps; }, [&](const std::string& stem) { return files && !stem.empty(); },
        [&](std::string_view cvar) { return KeyOfDefaults(cvar, caps); });
}

void TestPromptPictures() {
    larecomp::prompts::PromptPictures store;
    uint32_t version = 0;
    Bitmap out;
    CHECK(!store.Take(Slot::A, version, out));
    Bitmap one = larecomp::prompts::MakeBitmap(2, 2);
    store.Put(Slot::A, one);
    CHECK(store.Take(Slot::A, version, out) && version == 1 && out.rgba == one.rgba);
    CHECK(!store.Take(Slot::A, version, out));
    store.Put(Slot::A, one);  // the same pixels: nothing moved
    CHECK(!store.Take(Slot::A, version, out));
    one.rgba[0] = 9;
    store.Put(Slot::A, one);
    CHECK(store.Take(Slot::A, version, out) && version == 2 && out.rgba[0] == 9);
    store.Put(Slot::A, Bitmap{});
    CHECK(store.Take(Slot::A, version, out) && out.empty());
    uint32_t other = 0;
    CHECK(!store.Take(Slot::B, other, out));
}

void TestSlotTables() {
    CHECK(kSlotCount == 14);
    for (int i = 0; i < kSlotCount; ++i) {
        CHECK(int(kSlots[i].slot) == i);
        CHECK(kSlots[i].width == (i >= 11 ? 128 : 64));
        CHECK(kSlots[i].height == (i == 11 || i == 12 ? 128 : (kSlots[i].height == 32 ? 32 : 64)));
        CHECK(!kMenuCvar[i].empty());
        CHECK(kMenuCvar[i].substr(0, 6) == "kb_ui_");
        CHECK(kRoadCvar[i].empty() || kRoadCvar[i].substr(0, 9) == "kb_drive_");
        CHECK(int(kPsSources[i].slot) == i);
        CHECK(kPsSources[i].file != nullptr);
    }
    // the round Start and Back glyphs are the 64x32 bitmaps, everything else 64x64
    CHECK(Info(Slot::Start).height == 32 && Info(Slot::Back).height == 32);
    CHECK(Info(Slot::Phone).height == 64);
    CHECK(Info(Slot::Dpad).width == 128 && Info(Slot::Stick).height == 128);
    Slot s = Slot::A;
    CHECK(SlotFromName("LB", &s) && s == Slot::LB);
    CHECK(SlotFromName("rt", &s) && s == Slot::RT);
    CHECK(SlotFromName("Phone", &s) && s == Slot::Phone);
    CHECK(SlotFromName("Dpad", &s) && s == Slot::Dpad && SlotFromName("Stick", &s) && s == Slot::Stick);
    CHECK(!SlotFromName("L1", &s));
    CHECK(!SlotFromName("", &s));
}

void TestContext() {
    CHECK(ContextFor(false, false) == Context::Menu);  // the title and the sign-in: the menu's mapper answers
    CHECK(ContextFor(false, true) == Context::Menu);
    CHECK(ContextFor(true, true) == Context::Menu);    // a pause menu, a garage, a message box
    CHECK(ContextFor(true, false) == Context::Drive);  // the road
    CHECK(ContextForScreen(true, UiSignals{.movie = true}, "PHOTOALBUMMOVIE") == Context::Album);
    CHECK(ContextForScreen(true, UiSignals{.movie = true, .layer = true}, "PHOTOALBUMMOVIE") == Context::Album);  // the slot picker
    CHECK(ContextForScreen(true, UiSignals{.movie = true}, "GARAGEMOVIE") == Context::Menu);
}

void TestSteeringStopped() {
  const UiSignals road{}, box{.layer = true}, pause{.form = true, .movie = true}, garage{.movie = true}, over_pause{.form = true, .movie = true, .layer = true};
  CHECK(!ScreenStopsSteering(true, road, false, ""));
  // A tutorial hint: the car goes on being steered, while for the keys' prompts and the mouse (which go by the context) it is still a box.
  CHECK(ContextForScreen(true, box, "") == Context::Menu);
  CHECK(!ScreenStopsSteering(true, box, false, ""));
  CHECK(!ScreenStopsSteering(true, box, false, "HUDMOVIE"));
  // The first message of a new career is a form with no movie, over a game that runs.
  const UiSignals message{.form = true}, message_and_box{.form = true, .layer = true};
  CHECK(ContextForScreen(true, message, "") == Context::Menu);
  CHECK(!ScreenStopsSteering(true, message, false, ""));
  CHECK(!ScreenStopsSteering(true, message_and_box, false, "HUDMOVIE"));
  CHECK(ScreenStopsSteering(true, message, true, ""));
  CHECK(ScreenStopsSteering(false, message, false, ""));
  // A form of a screen with a movie (the full map) or over the garage's car view is that screen's.
  CHECK(ScreenStopsSteering(true, UiSignals{.form = true, .movie = true}, false, "NAVSYSMOVIE"));
  CHECK(ScreenStopsSteering(true, UiSignals{.form = true, .view = true}, false, ""));
  // A box over a game that is paused asks its question with the menu's keys alone.
  CHECK(ScreenStopsSteering(true, box, true, ""));
  CHECK(ScreenStopsSteering(true, over_pause, true, "PAUSEMOVIE"));
  CHECK(ScreenStopsSteering(true, pause, true, "PAUSEMOVIE"));
  // Screens stop the steering whether the game runs or not (online it does not pause).
  CHECK(ScreenStopsSteering(true, pause, false, "PAUSEMOVIE"));
  CHECK(ScreenStopsSteering(true, over_pause, false, "PAUSEMOVIE"));
  CHECK(ScreenStopsSteering(true, garage, false, "GARAGEMOVIE"));
  CHECK(ScreenStopsSteering(true, garage, false, "NAVSYSMOVIE"));
  CHECK(ScreenStopsSteering(false, road, false, ""));
  CHECK(ScreenStopsSteering(false, box, false, ""));
}

void TestKeyCvars() {
    // in a menu every slot uses its menu cvar only
    for (int i = 0; i < kSlotCount; ++i) {
        const auto m = KeyCvars(Slot(i), Context::Menu);
        CHECK(m[0] == kMenuCvar[i]);
        CHECK(m[1].empty());
    }
    // on the road: the road's cvar first, then the menu's; slots without a road key stay on the menu's
    auto a = KeyCvars(Slot::A, Context::Drive);
    CHECK(a[0] == "kb_drive_handbrake" && a[1] == "kb_ui_accept");
    auto x = KeyCvars(Slot::X, Context::Drive);
    CHECK(x[0] == "kb_drive_nitro" && x[1] == "kb_ui_x");
    auto lb = KeyCvars(Slot::LB, Context::Drive);
    CHECK(lb[0] == "kb_drive_special" && lb[1] == "kb_ui_lb");
    auto phone = KeyCvars(Slot::Phone, Context::Drive);
    CHECK(phone[0] == "kb_ui_select" && phone[1].empty());
    auto start = KeyCvars(Slot::Start, Context::Drive);
    CHECK(start[0] == "kb_ui_start" && start[1].empty());
}

void TestPickKey() {
    const std::set<std::string> some = {"Space"};
    CHECK(PickKey(Split("Return,Space"), [&](const std::string& k) { return some.count(k) != 0; }) == "Space");  // the first one that has a cap
    CHECK(PickKey(Split("Return,Escape"), [&](const std::string&) { return false; }) == "Return");              // none has: the first (the blank cap)
    CHECK(PickKey(Split(""), [&](const std::string&) { return true; }).empty());                                // no key at all: the art stays
}

void TestXbox() {
    // the Xbox family is the original art, in every context, with or without the other sources
    for (int i = 0; i < kSlotCount; ++i) {
        CHECK(For(Family::Xbox, Context::Menu, Slot(i)) == Art{});
        CHECK(For(Family::Xbox, Context::Drive, Slot(i)).kind == ArtKind::Original);
    }
}

void TestKeyboardContexts() {
    // the menu: the menu keys
    CHECK((For(Family::Keyboard, Context::Menu, Slot::A) == Art{ArtKind::KeyCap, "Return"}));
    CHECK((For(Family::Keyboard, Context::Menu, Slot::B) == Art{ArtKind::KeyCap, "Escape"}));
    CHECK((For(Family::Keyboard, Context::Menu, Slot::X) == Art{ArtKind::KeyCap, "X"}));
    CHECK((For(Family::Keyboard, Context::Menu, Slot::LB) == Art{ArtKind::KeyCap, "Q"}));
    CHECK((For(Family::Keyboard, Context::Menu, Slot::Back) == Art{ArtKind::KeyCap, "Tab"}));
    CHECK((For(Family::Keyboard, Context::Menu, Slot::Start) == Art{ArtKind::KeyCap, "Return"}));
    // the road: the driving keys of the buttons that have one, the menu keys of the rest
    CHECK((For(Family::Keyboard, Context::Drive, Slot::A) == Art{ArtKind::KeyCap, "Space"}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::B) == Art{ArtKind::KeyCap, "Control"}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::X) == Art{ArtKind::KeyCap, "Shift"}));  // "Shift,X,LMB": the first with a cap (the mouse button has none)
    CHECK((For(Family::Keyboard, Context::Drive, Slot::Y) == Art{ArtKind::KeyCap, "H"}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::RB) == Art{ArtKind::KeyCap, "V"}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::LT) == Art{ArtKind::KeyCap, "S"}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::RT) == Art{ArtKind::KeyCap, "W"}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::Back) == Art{ArtKind::KeyCap, "M"}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::LB) == Art{ArtKind::KeyCap, "F"}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::Start) == Art{ArtKind::KeyCap, "Return"}));  // no driving key: the menu's Start key
    CHECK((For(Family::Keyboard, Context::Drive, Slot::Phone) == Art{ArtKind::KeyCap, "Tab"}));      // the phone answers through the menu's Back key on the road too
    CHECK((For(Family::Keyboard, Context::Map, Slot::Dpad) == Art{ArtKind::File, "arrow_keys:Up,Down,Left,Right"}));
    CHECK((For(Family::Keyboard, Context::Map, Slot::Stick) == Art{ArtKind::File, "arrow_keys:Up,Down,Left,Right"}));
    // The vinyl editor: the stick is the menu direction keys, the d-pad (the camera's height) is the wheel.
    CHECK((For(Family::Keyboard, Context::VinylEdit, Slot::StickCap) == Art{ArtKind::File, "stick_keys"}));
    CHECK((VinylStickCapArt("Up,W", "Left,A", "Down,S", "Right,D") == Art{ArtKind::File, "stick_keys:W,A,S,D"}));
    CHECK((VinylStickCapArt("I", "J", "K", "L") == Art{ArtKind::File, "stick_keys:I,J,K,L"}));
    CHECK((VinylStickCapArt("Up", "", "Down", "Right") == Art{}));
    // The shape list: CHANGE SHAPE is the left and right keys, CAMERA HEIGHT the wheel.
    CHECK((For(Family::Keyboard, Context::VinylShapes, Slot::StickCap) == Art{ArtKind::File, "stick_sides"}));
    CHECK((VinylStickSidesArt("Left,A", "Right,D") == Art{ArtKind::File, "stick_keys:A,D"}));
    CHECK((VinylStickSidesArt("Left", "") == Art{}));
    // The layer list: MARK/UNMARK is the stick press's key, and nothing else on the page changes.
    CHECK((For(Family::Keyboard, Context::VinylLayers, Slot::StickCap) == Art{ArtKind::File, "stick_press"}));
    CHECK((VinylStickPressArt("M") == Art{ArtKind::File, "stick_keys:M"}));
    CHECK((VinylStickPressArt("") == Art{}));
    for (Slot pad : {Slot::Dpad, Slot::Stick}) {
      CHECK((Decide(Family::Keyboard, Context::VinylShapes, pad, {}, [](const std::string&) { return true; },
                    [](const std::string&) { return true; }, [](std::string_view) { return std::string(); }) ==
             Art{ArtKind::File, "mouse_wheel"}));
      CHECK((For(Family::Keyboard, Context::VinylLayers, pad) == For(Family::Keyboard, Context::Menu, pad)));
    }
    CHECK((For(Family::PlayStation, Context::VinylLayers, Slot::StickCap) == Art{}));
    CHECK((For(Family::PlayStation, Context::VinylShapes, Slot::StickCap) == Art{}));
    CHECK((For(Family::Keyboard, Context::Menu, Slot::StickCap) == Art{}));
    CHECK((For(Family::Keyboard, Context::Map, Slot::StickCap) == Art{ArtKind::File, "stick_keys"}));
    for (Slot pad : {Slot::Dpad, Slot::Stick})
      CHECK((Decide(Family::Keyboard, Context::VinylEdit, pad, {}, [](const std::string&) { return true; },
                    [](const std::string&) { return true; }, [](std::string_view) { return std::string(); }) == Art{ArtKind::File, "mouse_wheel"}));
    CHECK((For(Family::PlayStation, Context::VinylEdit, Slot::StickCap) == Art{}));
    CHECK((For(Family::Keyboard, Context::Menu, Slot::Dpad) == Art{}));   // the map and the photo album alone get arrow caps
    // the photo album: SELECT PHOTO and NEXT/PREV PHOTO draw the round pad (shared_50, the Stick slot), not the cross-shaped d-pad
    // bitmaps, so both show the menu's arrow keys; everything else is the menu's
    CHECK((For(Family::Keyboard, Context::Album, Slot::Stick) == Art{ArtKind::File, "arrow_keys:Up,Down,Left,Right"}));
    CHECK((For(Family::Keyboard, Context::Album, Slot::Dpad) == Art{ArtKind::File, "arrow_keys:Up,Down,Left,Right"}));
    for (int i = 0; i < kSlotCount; ++i)
      if (Slot(i) != Slot::Dpad && Slot(i) != Slot::Stick) CHECK(For(Family::Keyboard, Context::Album, Slot(i)) == For(Family::Keyboard, Context::Menu, Slot(i)));
    CHECK((For(Family::PlayStation, Context::Album, Slot::Stick) == Art{}));
    CHECK((For(Family::Xbox, Context::Album, Slot::Stick) == Art{}));
    CHECK((For(Family::PlayStation, Context::Album, Slot::Dpad) == Art{}));
    CHECK((For(Family::Xbox, Context::Album, Slot::Dpad) == Art{}));
    CHECK((For(Family::Keyboard, Context::Menu, Slot::Stick) == Art{}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::Dpad) == Art{}));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::Stick) == Art{}));
    CHECK((For(Family::Xbox, Context::Map, Slot::Stick) == Art{}));
    CHECK((For(Family::PlayStation, Context::Map, Slot::Dpad) == Art{}));
    CHECK((For(Family::PlayStation, Context::Map, Slot::Stick) == Art{}));
    auto yes_bitmap = [](const std::string&) { return true; };
    auto yes_file = [](const std::string&) { return true; };
    CHECK((PlayStationArt(Slot::Dpad, {}, yes_bitmap, yes_file) == Art{}));  // production guard: no file, even if has_file says yes
    CHECK((PlayStationArt(Slot::Stick, {}, yes_bitmap, yes_file) == Art{}));
    CHECK((PlayStationArt(Slot::LB, {}, [](const std::string&) { return false; }, yes_file) == Art{ArtKind::File, "ps_l1"}));
    CHECK((Decide(Family::Keyboard, Context::Map, Slot::Dpad, {}, [](const std::string&) { return true; },
                  [](const std::string&) { return true; }, [](std::string_view) { return std::string(); }) == Art{}));
    // the same slot differs between the contexts exactly where the road has its own key
    int differ = 0;
    for (int i = 0; i < kSlotCount; ++i)
        if (For(Family::Keyboard, Context::Menu, Slot(i)) != For(Family::Keyboard, Context::Drive, Slot(i))) ++differ;
    CHECK(differ == 9);  // A B X Y LB RB LT RT Back; Start and the phone do not
    // a key with no cap in the folder is still drawn (the blank cap); an empty binding leaves the original art
    const std::set<std::string> none;
    CHECK((For(Family::Keyboard, Context::Menu, Slot::X, true, true, none) == Art{ArtKind::KeyCap, "X"}));
    CHECK((Decide(Family::Keyboard, Context::Menu, Slot::X, {}, [](const std::string&) { return true; }, [](const std::string&) { return true; },
                  [](std::string_view) { return std::string(); }) == Art{}));
}

void TestPlayStation() {
    // the faces: the game's own bitmaps; the same in a menu and on the road
    CHECK((For(Family::PlayStation, Context::Menu, Slot::A) == Art{ArtKind::GameBitmap, "shared_24.dds"}));  // cross
    CHECK((For(Family::PlayStation, Context::Menu, Slot::B) == Art{ArtKind::GameBitmap, "shared_13.dds"}));  // circle
    CHECK((For(Family::PlayStation, Context::Menu, Slot::X) == Art{ArtKind::GameBitmap, "shared_15.dds"}));  // square
    CHECK((For(Family::PlayStation, Context::Menu, Slot::Y) == Art{ArtKind::GameBitmap, "shared_36.dds"}));  // triangle
    for (int i = 0; i < kSlotCount; ++i) CHECK(For(Family::PlayStation, Context::Menu, Slot(i)) == For(Family::PlayStation, Context::Drive, Slot(i)));
    // the shoulders, Options and Share are not identified in the dictionary: the shipped pictures
    CHECK((For(Family::PlayStation, Context::Menu, Slot::LB) == Art{ArtKind::File, "ps_l1"}));
    CHECK((For(Family::PlayStation, Context::Menu, Slot::RB) == Art{ArtKind::File, "ps_r1"}));
    CHECK((For(Family::PlayStation, Context::Menu, Slot::LT) == Art{ArtKind::File, "ps_l2"}));
    CHECK((For(Family::PlayStation, Context::Menu, Slot::RT) == Art{ArtKind::File, "ps_r2"}));
    CHECK((For(Family::PlayStation, Context::Menu, Slot::Start) == Art{ArtKind::File, "ps_options"}));
    CHECK((For(Family::PlayStation, Context::Menu, Slot::Back) == Art{ArtKind::File, "ps_share"}));
    CHECK((For(Family::PlayStation, Context::Menu, Slot::Phone) == Art{ArtKind::File, "ps_share"}));
    // a face whose bitmap is not in the dictionary falls back to its picture
    CHECK((For(Family::PlayStation, Context::Menu, Slot::A, false, true) == Art{ArtKind::File, "ps_cross"}));
    // nothing at all: the original art stays
    CHECK((For(Family::PlayStation, Context::Menu, Slot::LB, false, false) == Art{}));
    CHECK((For(Family::PlayStation, Context::Menu, Slot::A, false, false) == Art{}));
}

void TestPsOverride() {
    const auto ov = ParsePsMap(" LB=shared_8.dds, rb = shared_32.dds ,Back=shared_5.dds,nonsense,Q=shared_1.dds,A=");
    CHECK(ov.size() == 3);
    CHECK(ov[0].first == Slot::LB && ov[0].second == "shared_8.dds");
    CHECK(ov[1].first == Slot::RB && ov[1].second == "shared_32.dds");
    CHECK(ov[2].first == Slot::Back && ov[2].second == "shared_5.dds");
    CHECK(ParsePsMap("").empty());
    // the override wins over the table and the file when the bitmap is in the dictionary
    CHECK((For(Family::PlayStation, Context::Menu, Slot::LB, true, true, kAllCaps, ov) == Art{ArtKind::GameBitmap, "shared_8.dds"}));
    CHECK((For(Family::PlayStation, Context::Menu, Slot::A, true, true, kAllCaps, ov) == Art{ArtKind::GameBitmap, "shared_24.dds"}));  // not overridden
    // ... and is ignored when it names a bitmap the dictionary does not hold
    const Art skipped = Decide(
        Family::PlayStation, Context::Menu, Slot::LB, ov, [](const std::string& n) { return n != "shared_8.dds"; }, [](const std::string&) { return true; },
        [](std::string_view) { return std::string(); });
    CHECK((skipped == Art{ArtKind::File, "ps_l1"}));
}

void TestArtIdentity() {
    CHECK((Art{ArtKind::KeyCap, "Return"} == Art{ArtKind::KeyCap, "Return"}));
    CHECK((Art{ArtKind::KeyCap, "Return"} != Art{ArtKind::File, "Return"}));
    CHECK(Describe(Art{}) == "original");
    CHECK(Describe(Art{ArtKind::GameBitmap, "shared_24.dds"}) == "game:shared_24.dds");
    CHECK(Describe(Art{ArtKind::KeyCap, "Tab"}) == "key:Tab");
}

// ---- the DXT5 reading ----

// Builds a standard BC3 block by hand and returns it the way the guest holds it (pairs swapped).
void Guest(const uint8_t standard[16], uint8_t out[16]) { SwapGuestPairs(standard, out); }

void TestDecodeFlatBlocks() {
    // opaque red: alpha endpoints 255 and 255, every index 0; colour endpoints pure red, every index 0
    uint8_t std_block[16] = {255, 255, 0, 0, 0, 0, 0, 0, 0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0};
    uint8_t guest[16];
    Guest(std_block, guest);
    uint8_t px[64];
    DecodeBc3GuestBlock(guest, px);
    for (int i = 0; i < 16; ++i) {
        CHECK(px[i * 4 + 0] == 255);
        CHECK(px[i * 4 + 1] == 0);
        CHECK(px[i * 4 + 2] == 0);
        CHECK(px[i * 4 + 3] == 255);
    }
    // fully transparent white: alpha 0 / 0, colour white
    uint8_t clear[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0};
    Guest(clear, guest);
    DecodeBc3GuestBlock(guest, px);
    CHECK(px[3] == 0 && px[0] == 255 && px[1] == 255 && px[2] == 255);
}

void TestDecodeIndices() {
    // alpha 255 / 0 (eight levels: 255, 0, 218, 182, 145, 109, 72, 36) with the index of pixel i = i % 8; colour red / blue with the index of pixel i = i % 4
    uint8_t blk[16] = {255, 0};
    uint64_t abits = 0;
    for (int i = 0; i < 16; ++i) abits |= uint64_t(i % 8) << (3 * i);
    for (int i = 0; i < 6; ++i) blk[2 + i] = uint8_t((abits >> (8 * i)) & 0xFF);
    blk[8] = 0x00;  // c0 = 0xF800 (red)
    blk[9] = 0xF8;
    blk[10] = 0x1F;  // c1 = 0x001F (blue)
    blk[11] = 0x00;
    uint32_t cbits = 0;
    for (int i = 0; i < 16; ++i) cbits |= uint32_t(i % 4) << (2 * i);
    for (int i = 0; i < 4; ++i) blk[12 + i] = uint8_t((cbits >> (8 * i)) & 0xFF);
    uint8_t guest[16];
    Guest(blk, guest);
    uint8_t px[64];
    DecodeBc3GuestBlock(guest, px);
    const int want_alpha[8] = {255, 0, 218, 182, 145, 109, 72, 36};
    for (int i = 0; i < 16; ++i) CHECK(px[i * 4 + 3] == want_alpha[i % 8]);
    // colours: index 0 red, 1 blue, 2 two thirds red, 3 one third red
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0);       // pixel 0, index 0
    CHECK(px[4] == 0 && px[5] == 0 && px[6] == 255);       // pixel 1, index 1
    CHECK(px[8] == 170 && px[9] == 0 && px[10] == 85);     // pixel 2, index 2: (2*255+0)/3, (2*0+255)/3
    CHECK(px[12] == 85 && px[13] == 0 && px[14] == 170);   // pixel 3, index 3
    // the six-level alpha mode (a0 <= a1) has transparent and opaque entries at the end
    uint8_t six[16] = {10, 200, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint64_t sbits = 0;
    sbits |= uint64_t(6) << 0;  // pixel 0: index 6 = 0
    sbits |= uint64_t(7) << 3;  // pixel 1: index 7 = 255
    sbits |= uint64_t(2) << 6;  // pixel 2: index 2 = (4*10 + 1*200)/5 = 48
    for (int i = 0; i < 6; ++i) six[2 + i] = uint8_t((sbits >> (8 * i)) & 0xFF);
    Guest(six, guest);
    DecodeBc3GuestBlock(guest, px);
    CHECK(px[3] == 0 && px[7] == 255 && px[11] == 48);
}

void TestDecodeSurface() {
    // 8x8: four blocks, each a flat colour (red, green, blue, white), alpha opaque
    const uint16_t colours[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    std::vector<uint8_t> blocks;
    for (uint16_t c : colours) {
        uint8_t blk[16] = {255, 255, 0, 0, 0, 0, 0, 0, uint8_t(c & 0xFF), uint8_t(c >> 8), uint8_t(c & 0xFF), uint8_t(c >> 8), 0, 0, 0, 0};
        uint8_t guest[16];
        Guest(blk, guest);
        blocks.insert(blocks.end(), guest, guest + 16);
    }
    const std::vector<uint8_t> rgba = DecodeBc3GuestSurface(blocks, 8, 8);
    CHECK(rgba.size() == 8 * 8 * 4);
    auto at = [&](int x, int y, int c) { return rgba[(size_t(y) * 8 + x) * 4 + c]; };
    CHECK(at(0, 0, 0) == 255 && at(0, 0, 1) == 0);    // block 0 (top left): red
    CHECK(at(3, 3, 0) == 255 && at(3, 3, 1) == 0);
    CHECK(at(4, 0, 1) == 255 && at(4, 0, 0) == 0);    // block 1 (top right): green
    CHECK(at(0, 4, 2) == 255 && at(0, 4, 0) == 0);    // block 2 (bottom left): blue
    CHECK(at(7, 7, 0) == 255 && at(7, 7, 1) == 255 && at(7, 7, 2) == 255);  // block 3: white
    CHECK(at(7, 7, 3) == 255);
    // a wrong byte count or size gives nothing
    CHECK(DecodeBc3GuestSurface(blocks, 16, 8).empty());
    CHECK(DecodeBc3GuestSurface(blocks, 6, 8).empty());
    CHECK(DecodeBc3GuestSurface({}, 8, 8).empty());
}

}  // namespace

// The screens of the first P4 run (2026-11-15), as the three facts the game gives: the pause menu is on the form stack; the garage, its EXIT question and the full map are not, but
// FlashNavigator's current movie is GARAGEMOVIE / NAVSYSMOVIE; a road pop-up is a layer. The road has none of them, the phone is not one of them.
UiSignals Ui(bool form, bool movie, bool layer) {
    UiSignals s;
    s.form = form;
    s.movie = movie;
    s.layer = layer;
    return s;
}

void TestUiSignals() {
    const bool entered = true;
    // every screen the run visited
    CHECK(ContextFor(entered, Ui(false, false, false)) == Context::Drive);  // free roam: the HUD, and the phone's message over it
    CHECK(ContextFor(entered, Ui(true, false, false)) == Context::Menu);   // the pause menu (the run's one right answer)
    CHECK(ContextFor(entered, Ui(false, true, false)) == Context::Menu);   // the garage menu: GARAGEMOVIE, no form (FAILED in the run)
    CHECK(ContextFor(entered, Ui(false, true, true)) == Context::Menu);    // the EXIT question in the garage (FAILED in the run)
    CHECK(ContextFor(entered, Ui(false, true, false)) == Context::Menu);   // the full map: NAVSYSMOVIE (the caps were S W / CAPS / SHIFT / H)
    CHECK(ContextFor(entered, Ui(false, false, true)) == Context::Menu);   // a pop-up on the road
    CHECK(ContextFor(entered, Ui(true, true, true)) == Context::Menu);     // all of them
    // before the game is entered nothing matters: the menu's mapper answers
    for (int bits = 0; bits < 8; ++bits) CHECK(ContextFor(false, Ui(bits & 1, bits & 2, bits & 4)) == Context::Menu);
    // the old two-argument form is the same rule
    CHECK(ContextFor(true, false) == ContextFor(true, Ui(false, false, false)));
    CHECK(ContextFor(true, true) == ContextFor(true, Ui(true, false, false)));
    // the map is its own context while NAVSYSMOVIE is the current movie, even when the pause form is underneath it
    CHECK(ContextForScreen(true, Ui(false, true, false), "NAVSYSMOVIE") == Context::Map);
    CHECK(ContextForScreen(true, Ui(false, true, false), "GARAGEMOVIE") == Context::Menu);
    CHECK(ContextForScreen(true, Ui(true, true, false), "NAVSYSMOVIE") == Context::Map);
    CHECK(ContextForScreen(true, Ui(true, true, true), "NAVSYSMOVIE") == Context::Menu);
    CHECK(ContextForScreen(true, Ui(false, true, true), "NAVSYSMOVIE") == Context::Menu);
    CHECK(ContextForScreen(true, Ui(false, false, false), "NAVSYSMOVIE") == Context::Drive);
    CHECK(ContextForScreen(false, Ui(false, true, false), "NAVSYSMOVIE") == Context::Menu);
    CHECK(ContextForScreen(true, Ui(false, false, false), "HUDMOVIE") == Context::Drive);
    // The garage's car view selects no movie: it is a screen all the same, and B is the menu's back key there, not the driving key.
    UiSignals view;
    view.view = true;
    CHECK(view.any() && !(view == UiSignals{}));
    CHECK(ContextForScreen(true, view, "") == Context::Menu);
    CHECK((KeyCvars(Slot::B, ContextForScreen(true, view, ""))[0] == "kb_ui_back"));
    CHECK(DescribeUi(view, "") == "view");
    CHECK(ContextNeedsRepaint(Family::Keyboard, Context::Map, Context::Menu));
    CHECK(ContextNeedsRepaint(Family::Keyboard, Context::Menu, Context::Map));
    CHECK(ContextNeedsRepaint(Family::Keyboard, Context::Menu, Context::Drive));
    CHECK(!ContextNeedsRepaint(Family::Keyboard, Context::Map, Context::Map));
    CHECK(!ContextNeedsRepaint(Family::Xbox, Context::Map, Context::Menu));
    // any() and equality
    CHECK(!Ui(false, false, false).any());
    CHECK(Ui(false, false, true).any() && Ui(false, true, false).any() && Ui(true, false, false).any());
    CHECK(Ui(true, false, true) == Ui(true, false, true));
    CHECK(!(Ui(true, false, true) == Ui(true, true, true)));
    // the road's own movies are not screens: the HUD
    CHECK(IsRoadMovieName("HUDMOVIE"));
    CHECK(IsRoadMovieName("HUDMAPMOVIE"));
    CHECK(IsRoadMovieName("HUD"));
    CHECK(!IsRoadMovieName("GARAGEMOVIE"));
    CHECK(!IsRoadMovieName("NAVSYSMOVIE"));
    CHECK(!IsRoadMovieName("PAUSEMOVIE"));
    CHECK(!IsRoadMovieName("POPUPMOVIE"));
    CHECK(IsRoadMovieName("SIDEKICKMOVIE"));   // the phone's message comes over the road (if the statechart ever selects it, it is not a screen)
    CHECK(!IsRoadMovieName("PROMPTMOVIE"));    // the prompt bar is drawn over every screen: not listed, so a statechart screen that selects it still counts
    CHECK(!IsRoadMovieName(""));               // an entry the movie map does not know is a screen of unknown name
    CHECK(!IsRoadMovieName("HU"));
    // the reason text of the log line
    CHECK(DescribeUi(Ui(false, false, false), "") == "none");
    CHECK(DescribeUi(Ui(true, false, false), "") == "form");
    // Start's key is off on a pause page, with or without a form; the lingering movie over a running game and other paused screens are not one.
    CHECK(PausePageUp(true, "PAUSEMOVIE"));
    CHECK(!PausePageUp(false, "PAUSEMOVIE"));
    CHECK(!PausePageUp(true, "NAVSYSMOVIE"));
    CHECK(!PausePageUp(true, ""));
    CHECK(DescribeUi(Ui(false, true, false), "GARAGEMOVIE") == "movie GARAGEMOVIE");
    CHECK(DescribeUi(Ui(false, true, false), "") == "movie");
    CHECK(DescribeUi(Ui(false, true, true), "GARAGEMOVIE") == "movie GARAGEMOVIE+layer");
    CHECK(DescribeUi(Ui(true, true, true), "NAVSYSMOVIE") == "form+movie NAVSYSMOVIE+layer");
}

// The context follows the game live: the keyboard's caps are repainted exactly when the context turns, and only for the keyboard family. A walk through the run's screens.
void TestContextFollowsLive() {
    struct Step {
        const char* what;
        Family family;
        bool entered;
        UiSignals ui;
        const char* movie;
        bool repaint;  // the poll that sees this repaints
    };
    Context painted = Context::Menu;  // the first repaint of a run (the title: the menu's)
    const Step steps[] = {
        {"the title, keyboard", Family::Keyboard, false, Ui(false, false, false), "", false},
        {"in free roam", Family::Keyboard, true, Ui(false, false, false), "", true},
        {"the same poll again", Family::Keyboard, true, Ui(false, false, false), "", false},
        {"the pause menu opens", Family::Keyboard, true, Ui(true, false, false), "PAUSEMOVIE", true},
        {"...a movie too", Family::Keyboard, true, Ui(true, true, false), "PAUSEMOVIE", false},
        {"the map opens from the pause menu", Family::Keyboard, true, Ui(true, true, false), "NAVSYSMOVIE", true},
        {"the pause menu closes", Family::Keyboard, true, Ui(false, false, false), "", true},
        {"the map opens", Family::Keyboard, true, Ui(false, true, false), "NAVSYSMOVIE", true},
        {"the map closes", Family::Keyboard, true, Ui(false, false, false), "", true},
        {"the garage menu", Family::Keyboard, true, Ui(false, true, false), "GARAGEMOVIE", true},
        {"the EXIT question over it", Family::Keyboard, true, Ui(false, true, true), "GARAGEMOVIE", false},
        {"a pad is used: Xbox art", Family::Xbox, true, Ui(false, true, true), "GARAGEMOVIE", false},
        {"back on the road with the pad", Family::Xbox, true, Ui(false, false, false), "", false},
    };
    for (const Step& st : steps) {
        const Context now = ContextForScreen(st.entered, st.ui, st.movie);
        const bool need = ContextNeedsRepaint(st.family, now, painted);
        if (need != st.repaint) std::printf("  context step '%s': repaint %d, wanted %d\n", st.what, need ? 1 : 0, st.repaint ? 1 : 0);
        CHECK(need == st.repaint);
        if (need) painted = now;
    }
    // the repaint that a change of family makes records the context too (RepaintPrompts): so a key after the pad's stretch does not need a second one
    painted = ContextForScreen(true, Ui(false, false, false), "");  // the repaint for the family change, on the road
    CHECK(!ContextNeedsRepaint(Family::Keyboard, Context::Drive, painted));
    // the pad's families never repaint for a context
    CHECK(!ContextNeedsRepaint(Family::Xbox, Context::Menu, Context::Drive));
    CHECK(!ContextNeedsRepaint(Family::PlayStation, Context::Drive, Context::Menu));
    CHECK(!ContextNeedsRepaint(Family::PlayStation, Context::Menu, Context::Drive));
    // the keys each screen gets: the map's zoom is PageUp / PageDown and its exit Escape, not S / W / CAPS (what the run painted); the garage's back is Escape
    const Art map_lt = For(Family::Keyboard, ContextFor(true, Ui(false, true, false)), Slot::LT);
    CHECK((map_lt == Art{ArtKind::KeyCap, "PageUp"}));
    const Art map_b = For(Family::Keyboard, ContextFor(true, Ui(false, true, false)), Slot::B);
    CHECK((map_b == Art{ArtKind::KeyCap, "Escape"}));
    const Art road_b = For(Family::Keyboard, ContextFor(true, Ui(false, false, false)), Slot::B);
    CHECK((road_b == Art{ArtKind::KeyCap, "Control"}));
    // the phone: the same cap on the road and in a menu (the Back / Select key: it answers through the menu's mapper)
    CHECK((For(Family::Keyboard, Context::Drive, Slot::Phone) == For(Family::Keyboard, Context::Menu, Slot::Phone)));
    CHECK((For(Family::Keyboard, Context::Drive, Slot::Phone) == Art{ArtKind::KeyCap, "Tab"}));
}


// ---- prompt_art.h: the rule that fits a replacement into the ink of the glyph it replaces -----------------------------------------------------------------

void FillRect(Bitmap& b, int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t bl, uint8_t a) {
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            uint8_t* p = &b.rgba[(size_t(y) * b.width + size_t(x)) * 4];
            p[0] = r;
            p[1] = g;
            p[2] = bl;
            p[3] = a;
        }
    }
}

bool Near(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

constexpr double kPhoneLight = 155.0;  // the Sidekick phone's bar (prompt_glyphs.h kPhoneBackdrop)
constexpr double kDark = 24.0;         // the prompt bars of the menus

// A thin dark ring (2.6 px) with a dark arrow, on transparent, one ink colour: the simplest line art (box 13..50 of 64).
Bitmap ThinRing() {
    Bitmap b = MakeBitmap(64, 64);
    DrawRing(b, InkBox{13, 13, 50, 50}, 2.6);
    FillRect(b, 27, 27, 34, 36, 0, 0, 0, 255);
    const double ink[3] = {66.0, 66.0, 66.0};
    Tint(b, ink);
    return b;
}

// The Sidekick phone's own accept glyph as the dump of the first run holds it (sidekick_106_64x64.rgba): fully opaque, a LIGHT disc (231) with a dark rim (115, 3 px) and a dark arrow
// (66), box 12..51 x 14..48. The movie draws it darkened (about x0.69, which is why it shows on the bar as a dark ring and a dark arrow with the bar showing through the disc).
Bitmap PhoneOriginal() {
    Bitmap b = MakeBitmap(64, 64);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const double px = double(x) + 0.5 - 32.0, py = double(y) + 0.5 - 31.5;
            const bool outer = (px / 20.0) * (px / 20.0) + (py / 17.5) * (py / 17.5) <= 1.0;
            const bool inner = (px / 17.0) * (px / 17.0) + (py / 14.5) * (py / 14.5) <= 1.0;
            if (!outer) continue;
            const uint8_t v = inner ? 231 : 115;
            FillRect(b, x, y, x, y, v, v, v, 255);
        }
    }
    FillRect(b, 26, 27, 35, 36, 66, 66, 66, 255);  // the arrow
    return b;
}

// The shipped Create picture: a white pill, tall (12 x 36 of 24 x 44), on transparent.
Bitmap Pill() {
    Bitmap b = MakeBitmap(24, 44);
    FillRect(b, 6, 4, 17, 39, 255, 255, 255, 255);
    return b;
}

// A key cap picture: an opaque white cap (60 x 52 at 2..61, 6..57 of 64 x 64) with a 2 px black border and a black block for the key name.
Bitmap CapPicture() {
    Bitmap b = MakeBitmap(64, 64);
    FillRect(b, 2, 6, 61, 57, 0, 0, 0, 255);
    FillRect(b, 4, 8, 59, 55, 255, 255, 255, 255);
    FillRect(b, 22, 26, 40, 36, 0, 0, 0, 255);
    return b;
}

void TestInkMeasure() {
    Bitmap b = MakeBitmap(20, 10);
    CHECK(!MeasureInk(b).valid());  // nothing drawn: no ink, no box
    CHECK(!MeasureInk(Bitmap{}).valid());
    FillRect(b, 3, 2, 12, 7, 200, 100, 50, 255);
    Ink ink = MeasureInk(b);
    CHECK(ink.valid());
    CHECK((ink.box == InkBox{3, 2, 12, 7}));
    CHECK(ink.box.width() == 10 && ink.box.height() == 6 && ink.pixels == 60);
    CHECK(Near(ink.solidity, 1.0, 1e-9));
    CHECK(Near(ink.rgb[0], 200, 1e-6) && Near(ink.rgb[1], 100, 1e-6) && Near(ink.rgb[2], 50, 1e-6));
    CHECK(Near(ink.luma, 0.299 * 200 + 0.587 * 100 + 0.114 * 50, 1e-6));
    // the threshold: alpha 32 is not ink, 33 is (the soft edge of a scaled picture stays out of the box, the body does not)
    Bitmap edge = MakeBitmap(10, 10);
    FillRect(edge, 4, 4, 4, 4, 255, 255, 255, 32);
    CHECK(!MeasureInk(edge).valid());
    FillRect(edge, 4, 4, 4, 4, 255, 255, 255, 33);
    CHECK(MeasureInk(edge).valid());
    // the colour is weighted by alpha: a solid red pixel and a faint (85 / 255) blue one
    Bitmap two = MakeBitmap(4, 1);
    FillRect(two, 0, 0, 0, 0, 255, 0, 0, 255);
    FillRect(two, 3, 0, 3, 0, 0, 0, 255, 85);
    const Ink tw = MeasureInk(two);
    CHECK((tw.box == InkBox{0, 0, 3, 0}));
    CHECK(Near(tw.rgb[0], 255.0 * 1.0 / (1.0 + 1.0 / 3.0), 1e-6) && Near(tw.rgb[2], 255.0 * (1.0 / 3.0) / (1.0 + 1.0 / 3.0), 1e-6));
    // a hole inside the box lowers the solidity (a ring is about a third of its box)
    const Ink ring = MeasureInk(ThinRing());
    CHECK((ring.box == InkBox{13, 13, 50, 50}));
    CHECK(ring.solidity > 0.2 && ring.solidity < 0.45);
    CHECK(Near(ring.luma, 66.0, 0.01));
    CHECK(Near(ring.line_rgb[0], 66.0, 0.01) && Near(ring.mark_rgb[2], 66.0, 0.01) && ring.line_alpha == 255.0);  // one ink colour: the dark band and the marks are all of it
    // the contrast against a backdrop: dark ink on the phone's light bar, light ink on a dark one; |luma - backdrop|, alpha weighted
    CHECK(Near(InkContrast(ThinRing(), kPhoneLight), 155.0 - 66.0, 0.01));
    Bitmap white = MakeBitmap(8, 8);
    FillRect(white, 0, 0, 7, 7, 255, 255, 255, 255);
    CHECK(Near(InkContrast(white, kDark), 255.0 - 24.0, 0.01));
    CHECK(Near(InkContrast(MakeBitmap(8, 8), kDark), 0.0, 1e-9));
    CHECK(Near(MeasureOriginal(white, kDark).contrast, 231.0, 0.01));
}

void TestInkColoursAsEncoded() {
    // the phone's bitmap: a light disc, a dark rim, a dark arrow. Its ink colours as the bitmap holds them: the mean says light, the dark band is the rim and the arrow, the marks are the arrow
    const Ink orig = MeasureOriginal(PhoneOriginal(), kPhoneLight);
    CHECK((orig.box == InkBox{12, 14, 51, 48}));
    CHECK(orig.luma > 150.0);                                                  // the mean ink is light: a luma guess on it says "light on dark"
    CHECK(Near(orig.mark_rgb[0], 66.0, 0.5) && Near(orig.mark_luma, 66.0, 0.5));  // the marks: the arrow
    CHECK(orig.line_rgb[0] > 90.0 && orig.line_rgb[0] < 115.0);                // the dark band: the rim (115) and the arrow (66), the rim's pixels the most
    CHECK(orig.line_alpha == 255.0 && orig.peak_alpha == 255.0);
    CHECK(Near(orig.stroke, 3.0, 0.4));                                        // the rim's width, not the disc's (the disc is lighter than the dark band)
    CHECK(IsDarkOnLight(orig, kPhoneLight));                                   // its marks are far darker than the bar
    CHECK(!IsDarkOnLight(orig, kDark));                                        // on a dark bar nothing is 40 darker
    // a tab on a dark bar: a light body (231) with dark letters (40): the marks are dark too, and still no line art (the bar is dark: kToneGap)
    Bitmap tab = MakeBitmap(64, 64);
    FillRect(tab, 14, 14, 52, 50, 231, 231, 231, 255);
    FillRect(tab, 24, 24, 40, 40, 40, 40, 40, 255);
    CHECK(!IsDarkOnLight(MeasureOriginal(tab, kDark), kDark));
    // a flat picture: every ink pixel is both the dark band and the marks
    Bitmap flat = MakeBitmap(10, 10);
    FillRect(flat, 2, 2, 7, 7, 120, 130, 140, 255);
    const Ink f = MeasureInk(flat);
    CHECK(Near(f.line_rgb[1], 130.0, 1e-6) && Near(f.mark_rgb[2], 140.0, 1e-6));
}

void TestBoxWithin() {
    const InkBox outer{13, 13, 50, 50};
    CHECK(BoxWithin(InkBox{13, 13, 50, 50}, outer, 0));
    CHECK(BoxWithin(InkBox{14, 20, 40, 50}, outer, 0));
    CHECK(!BoxWithin(InkBox{12, 13, 50, 50}, outer, 0));
    CHECK(BoxWithin(InkBox{12, 12, 51, 51}, outer, 1));  // the slack of one pixel on every side
    CHECK(!BoxWithin(InkBox{11, 13, 50, 50}, outer, 1));
    CHECK(!BoxWithin(InkBox{15, 1, 47, 62}, outer, 1));  // the first run's PlayStation Create button: the whole bitmap
    CHECK(!BoxWithin(InkBox{}, outer, 1) && !BoxWithin(outer, InkBox{}, 1));  // no ink on either side is no answer
}

void TestFitSize() {
    CHECK(FitSize(30, 30, 61, 61).w == 61 && FitSize(30, 30, 61, 61).h == 61);  // a 32x32 face into the 61 pixel ink box of a ball: exact, not 60 for a float's sake
    const Size tall = FitSize(20, 40, 32, 32);
    CHECK(tall.w == 16 && tall.h == 32);  // the aspect is kept: the tall side decides
    const Size wide = FitSize(60, 52, 38, 38);
    CHECK(wide.w == 38 && wide.h == 32);  // a TAB cap in the phone's ring box: rounded down, never over
    const Size thin = FitSize(100, 1, 10, 10);
    CHECK(thin.w == 10 && thin.h == 1);  // at least one pixel
    CHECK(FitSize(0, 5, 10, 10).w == 0 && FitSize(5, 5, 0, 10).h == 0);
    for (int sw = 3; sw < 90; sw += 7) {
        for (int sh = 2; sh < 90; sh += 11) {
            const Size r = FitSize(sw, sh, 38, 29);
            CHECK(r.w >= 1 && r.w <= 38 && r.h >= 1 && r.h <= 29);  // never over the box
            CHECK(r.w == 38 || r.h == 29 || r.w == 1 || r.h == 1);   // and it fills one of the box's sides
        }
    }
}

void TestResample() {
    Bitmap block = MakeBitmap(8, 8);
    FillRect(block, 0, 0, 7, 7, 10, 120, 240, 255);
    const Bitmap small = Resample(block, 4, 4);
    CHECK(small.width == 4 && small.height == 4);
    bool same = true;
    for (size_t i = 0; i < 16; ++i) same = same && small.rgba[i * 4 + 0] == 10 && small.rgba[i * 4 + 1] == 120 && small.rgba[i * 4 + 2] == 240 && small.rgba[i * 4 + 3] == 255;
    CHECK(same);  // a flat picture stays flat
    const Bitmap big = Resample(Resample(block, 2, 2), 8, 8);
    CHECK(big.rgba[(3 * 8 + 3) * 4 + 0] == 10 && big.rgba[(3 * 8 + 3) * 4 + 3] == 255);
    // a transparent half does not tint the edge: red on the left, nothing (colour 0) on the right
    Bitmap half = MakeBitmap(4, 1);
    FillRect(half, 0, 0, 1, 0, 255, 0, 0, 255);
    const Bitmap h2 = Resample(half, 2, 1);
    CHECK(h2.rgba[0] == 255 && h2.rgba[3] == 255);  // the left pixel
    CHECK(h2.rgba[7] == 0);                          // the right one is empty
    Bitmap three = MakeBitmap(3, 1);
    FillRect(three, 0, 0, 0, 0, 255, 0, 0, 255);
    const Bitmap t1 = Resample(three, 1, 1);
    CHECK(t1.rgba[0] == 255 && t1.rgba[1] == 0 && t1.rgba[3] == 85);  // a third of it is red: alpha a third, colour still red
    CHECK(Resample(Bitmap{}, 4, 4).empty() && Resample(block, 0, 4).empty());
}

void TestStrokeWidth() {
    Bitmap ring = MakeBitmap(64, 64);
    DrawRing(ring, InkBox{10, 10, 53, 53}, 3.0);
    CHECK(Near(StrokeWidth(ring, InkBox{10, 10, 53, 53}), 3.0, 0.35));
    Bitmap thin = MakeBitmap(64, 64);
    DrawRing(thin, InkBox{10, 10, 53, 53}, 1.5);
    CHECK(Near(StrokeWidth(thin, InkBox{10, 10, 53, 53}), 1.5, 0.35));
    CHECK(Near(MeasureInk(ThinRing()).stroke, 2.6, 0.4));  // the arrow in the middle does not count: the first run from the left is the ring's
    CHECK(Near(MeasureInk(PhoneOriginal()).stroke, 3.0, 0.4));  // the rim of a light disc: only the dark band counts, not the disc inside it
    Bitmap rect = MakeBitmap(20, 10);
    FillRect(rect, 3, 2, 12, 7, 255, 255, 255, 255);
    CHECK(Near(StrokeWidth(rect, InkBox{3, 2, 12, 7}), 10.0, 1e-9));  // a solid picture gives its width: the caller clamps it
    CHECK(StrokeWidth(MakeBitmap(8, 8), InkBox{0, 0, 7, 7}) == 0.0);
    CHECK(StrokeWidth(rect, InkBox{}) == 0.0 && StrokeWidth(rect, InkBox{0, 0, 99, 99}) == 0.0);
}

void TestDrawRingAndDilate() {
    Bitmap canvas = MakeBitmap(64, 64);
    DrawRing(canvas, InkBox{13, 13, 50, 50}, 2.6);
    const Ink ink = MeasureInk(canvas);
    CHECK((ink.box == InkBox{13, 13, 50, 50}));  // the outer edge touches the box and stays in it
    CHECK(AlphaAt(canvas, 32, 32) == 0);         // hollow
    CHECK(AlphaAt(canvas, 13, 32) > 200);        // the left side of the ring
    Bitmap dot = MakeBitmap(9, 9);
    FillRect(dot, 4, 4, 4, 4, 0, 0, 0, 255);
    const Bitmap grown = DilateAlpha(dot, 2);
    CHECK(AlphaAt(grown, 4, 4) == 255 && AlphaAt(grown, 6, 4) == 255 && AlphaAt(grown, 4, 2) == 255);
    CHECK(AlphaAt(grown, 7, 4) == 0 && AlphaAt(grown, 0, 0) == 0);
    CHECK(DilateAlpha(dot, 0).rgba == dot.rgba);
    // the outline band of a silhouette: after erosions only the inside is left
    Bitmap sq = MakeBitmap(10, 10);
    FillRect(sq, 1, 1, 8, 8, 255, 255, 255, 255);
    const std::vector<uint8_t> inner = InnerOfSilhouette(sq, 2);
    CHECK(inner[size_t(1) * 10 + 1] == 0 && inner[size_t(2) * 10 + 2] == 0);  // the two outermost rings are gone
    CHECK(inner[size_t(3) * 10 + 3] == 1 && inner[size_t(5) * 10 + 5] == 1);
    CHECK(InnerOfSilhouette(sq, 0)[size_t(1) * 10 + 1] == 1);
}

void TestFitSolid() {
    // a light-on-dark original (a tab on a dark prompt bar): the replacement keeps its own tones and goes into the original's box, centred, keeping its aspect
    Bitmap light = MakeBitmap(64, 64);
    FillRect(light, 10, 8, 41, 39, 200, 200, 200, 255);
    const Ink orig = MeasureOriginal(light, kDark);
    CHECK(!IsDarkOnLight(orig, kDark));
    Bitmap src = MakeBitmap(24, 44);
    FillRect(src, 2, 2, 21, 41, 255, 255, 255, 255);  // 20 x 40 of ink in a transparent margin
    const Fitted f = FitArt(src, Shape::Pictogram, orig, kDark, 64, 64);
    CHECK(f.look == Look::Solid && f.bitmap.width == 64 && f.bitmap.height == 64);
    const Ink got = MeasureInk(f.bitmap);
    CHECK((got.box == InkBox{18, 8, 33, 39}));  // 16 x 32: the tall side fills the box's height, centred across its width
    CHECK(Near(got.luma, 255.0, 0.01));          // its own tones
    const FitCheck check = CheckFit(orig, f.bitmap, kDark);
    CHECK(check.look == Look::Solid && check.box_ok && check.tone_ok && check.ok());
    // a picture much bigger than the bitmap still ends inside the box
    Bitmap huge = MakeBitmap(128, 128);
    FillRect(huge, 0, 0, 127, 127, 255, 255, 255, 255);
    CHECK((MeasureInk(FitArt(huge, Shape::Cap, orig, kDark, 64, 64).bitmap).box == InkBox{10, 8, 41, 39}));
    // a small one is brought up to the box (the game's 32 x 32 faces fill the 64 x 64 slot)
    Bitmap face = MakeBitmap(32, 32);
    FillRect(face, 1, 1, 30, 30, 90, 90, 120, 255);
    Bitmap ball = MakeBitmap(64, 64);
    FillRect(ball, 1, 1, 61, 61, 60, 160, 20, 255);
    const Ink ball_ink = MeasureOriginal(ball, kDark);
    CHECK((MeasureInk(FitArt(face, Shape::Pictogram, ball_ink, kDark, 64, 64).bitmap).box == InkBox{1, 1, 61, 61}));
    // no ink in the original (nothing to measure): the whole canvas is the box
    CHECK((MeasureInk(FitArt(src, Shape::Pictogram, Ink{}, kDark, 64, 64).bitmap).box == InkBox{16, 0, 47, 63}));  // 20 x 40 fitted into 64 x 64 is 32 x 64
    // a source without ink gives nothing
    CHECK(FitArt(MakeBitmap(8, 8), Shape::Cap, orig, kDark, 64, 64).bitmap.empty());
    // the transparent surround carries the art's colour, not black (a block compressor and the GPU's filter read it)
    CHECK(f.bitmap.rgba[3] == 0 && f.bitmap.rgba[0] == 255 && f.bitmap.rgba[1] == 255);
}

uint8_t RgbAt(const Bitmap& b, int x, int y, int c) { return b.rgba[(size_t(y) * b.width + size_t(x)) * 4 + size_t(c)]; }

void TestFitLineOnThePhone() {
    const Ink orig = MeasureOriginal(PhoneOriginal(), kPhoneLight);
    CHECK(IsDarkOnLight(orig, kPhoneLight));

    // PlayStation: a ring on the original's box with the Create picture inside; the ring in the colour of the original's rim, the symbol in the colour of its arrow, the original's stroke
    const Fitted ps = FitArt(Pill(), Shape::Pictogram, orig, kPhoneLight, 64, 64);
    CHECK(ps.look == Look::Line && ps.bitmap.width == 64 && ps.bitmap.height == 64);
    const Ink ps_ink = MeasureInk(ps.bitmap);
    CHECK((ps_ink.box == InkBox{12, 14, 51, 48}));  // the ring IS the box: the symbol is inside it
    CHECK(AlphaAt(ps.bitmap, 32, 22) == 255 && AlphaAt(ps.bitmap, 32, 32) == 255);  // the symbol sits in the middle of the ring (the pill's body)
    CHECK(AlphaAt(ps.bitmap, 20, 32) == 0 && AlphaAt(ps.bitmap, 24, 32) == 0);      // the ring's hollow is open around it: transparent, the bar shows through, as through the disc
    CHECK(Near(RgbAt(ps.bitmap, 32, 30, 0), orig.mark_rgb[0], 1.0));                // the symbol: the arrow's own colour (it is what the movie darkens)
    CHECK(Near(RgbAt(ps.bitmap, 13, 31, 0), orig.line_rgb[0], 1.0) && AlphaAt(ps.bitmap, 13, 31) == 255);  // the ring: the rim's own colour, full alpha
    const FitCheck c1 = CheckFit(orig, ps.bitmap, kPhoneLight);
    CHECK(c1.look == Look::Line && c1.box_ok && c1.tone_ok && c1.ok());
    CHECK(c1.colour_diff <= kColourTolerance && Near(c1.alpha, c1.original_alpha, kAlphaTolerance));

    // keyboard: the cap's outline and its name at the ring's size; the outline in the rim's colour and the ring's weight, the name in the arrow's colour
    const Fitted kb = FitArt(CapPicture(), Shape::Cap, orig, kPhoneLight, 64, 64);
    CHECK(kb.look == Look::Line);
    const Ink kb_ink = MeasureInk(kb.bitmap);
    CHECK(BoxWithin(kb_ink.box, orig.box, kBoxSlack));
    CHECK(kb_ink.box.width() >= 38 && kb_ink.box.height() >= 30 && kb_ink.box.height() < kb_ink.box.width());  // the 60 x 52 cap keeps its aspect in the 40 x 35 box
    CHECK(AlphaAt(kb.bitmap, 32, 31) == 255 && Near(RgbAt(kb.bitmap, 32, 31, 0), orig.mark_rgb[0], 1.0));  // the key name block is in the middle, in the arrow's colour
    CHECK(AlphaAt(kb.bitmap, 20, 22) == 0);                                                                // the cap's face is open (transparent): outline and name only
    CHECK(Near(RgbAt(kb.bitmap, 13, 31, 0), orig.line_rgb[0], 1.0) && AlphaAt(kb.bitmap, 13, 31) > 200);  // the outline's left side: the rim's colour, thickened to about the ring's weight
    const FitCheck c2 = CheckFit(orig, kb.bitmap, kPhoneLight);
    CHECK(c2.look == Look::Line && c2.box_ok && c2.tone_ok && c2.ok());
    // no fill anywhere: the interior of a line art is transparent, so the bar shows through exactly where it shows through the original's disc once the movie has darkened it
    int opaque_inside = 0;
    for (int y = 20; y < 44; ++y)
        for (int x = 18; x < 24; ++x) opaque_inside += AlphaAt(kb.bitmap, x, y) > 0 ? 1 : 0;
    CHECK(opaque_inside == 0);
}

void TestLineArtKeepsTheOriginalsEncoding() {
    // an original whose strokes are semi-transparent and tinted (alpha 200, colour 90,80,70): the replacement's strokes have that colour and reach that alpha, not 255 and not a grey of our own
    Bitmap orig_bmp = MakeBitmap(64, 64);
    DrawRing(orig_bmp, InkBox{13, 13, 50, 50}, 2.6);
    const double tint[3] = {90.0, 80.0, 70.0};
    Tint(orig_bmp, tint);
    ScaleAlpha(orig_bmp, 200.0 / 255.0);
    const Ink orig = MeasureOriginal(orig_bmp, kPhoneLight);
    CHECK(orig.line_alpha == 200.0 && Near(orig.line_rgb[1], 80.0, 0.01));
    const Fitted ps = FitArt(Pill(), Shape::Pictogram, orig, kPhoneLight, 64, 64);
    CHECK(ps.look == Look::Line);
    CHECK(MeasureInk(ps.bitmap).peak_alpha == 200.0);
    CHECK(Near(RgbAt(ps.bitmap, 32, 30, 0), 90.0, 1.0) && Near(RgbAt(ps.bitmap, 32, 30, 1), 80.0, 1.0) && Near(RgbAt(ps.bitmap, 32, 30, 2), 70.0, 1.0));
    CHECK(CheckFit(orig, ps.bitmap, kPhoneLight).ok());
    const Fitted kb = FitArt(CapPicture(), Shape::Cap, orig, kPhoneLight, 64, 64);
    CHECK(MeasureInk(kb.bitmap).peak_alpha == 200.0 && CheckFit(orig, kb.bitmap, kPhoneLight).ok());
    // Over() mixes colours by alpha (the symbol over the ring): half a red over an opaque blue is purple, fully opaque
    Bitmap dst = MakeBitmap(2, 1);
    FillRect(dst, 0, 0, 1, 0, 0, 0, 255, 255);
    Bitmap src = MakeBitmap(1, 1);
    FillRect(src, 0, 0, 0, 0, 255, 0, 0, 128);
    Over(dst, src, 0, 0);
    CHECK(Near(RgbAt(dst, 0, 0, 0), 128.0, 1.0) && Near(RgbAt(dst, 0, 0, 2), 127.0, 1.0) && AlphaAt(dst, 0, 0) == 255 && RgbAt(dst, 1, 0, 2) == 255);
    Bitmap clear = MakeBitmap(1, 1);
    Over(clear, src, 0, 0);
    CHECK(RgbAt(clear, 0, 0, 0) == 255 && AlphaAt(clear, 0, 0) == 128);  // over nothing: the source as it is
}

void TestCheckFitCatchesTheFirstRun() {
    const Ink orig = MeasureOriginal(PhoneOriginal(), kPhoneLight);
    // the first run's PlayStation Create button: a white pill over the whole bitmap (box 15..47 x 1..62), white where the original is dark grey
    Bitmap first_ps = MakeBitmap(64, 64);
    FillRect(first_ps, 15, 1, 47, 62, 255, 255, 255, 255);
    const FitCheck bad = CheckFit(orig, first_ps, kPhoneLight);
    CHECK(bad.look == Look::Line && !bad.box_ok && !bad.tone_ok && !bad.ok());  // it spills out of the ring's box and its ink colour is 150 levels off
    CHECK(bad.colour_diff > 100.0);
    // the second run's: inside the box, but still white (the box is right, the encoding is not)
    const Fitted right = FitArt(Pill(), Shape::Pictogram, orig, kPhoneLight, 64, 64);
    Bitmap white = right.bitmap;
    const double ink_white[3] = {255.0, 255.0, 255.0};
    Tint(white, ink_white);
    const FitCheck second = CheckFit(orig, white, kPhoneLight);
    CHECK(second.box_ok && !second.tone_ok && !second.ok());
    // a lighter grey (a good 36 levels off) fails, a few levels off passes
    Bitmap lighter = right.bitmap;
    const double grey_140[3] = {140.0, 140.0, 140.0};
    Tint(lighter, grey_140);
    CHECK(CheckFit(orig, lighter, kPhoneLight).box_ok && !CheckFit(orig, lighter, kPhoneLight).tone_ok);
    Bitmap close = right.bitmap;
    Tint(close, orig.line_rgb);
    CHECK(CheckFit(orig, close, kPhoneLight).ok());
    // the alpha has to match too: half transparent strokes are not the original's
    Bitmap faint = right.bitmap;
    ScaleAlpha(faint, 0.5);
    const FitCheck half = CheckFit(orig, faint, kPhoneLight);
    CHECK(half.box_ok && !half.tone_ok);
    // the first run's TAB cap: opaque, 60 pixels wide, a light face
    const FitCheck cap = CheckFit(orig, CapPicture(), kPhoneLight);
    CHECK(!cap.box_ok && !cap.ok());
    // a solid glyph on a dark bar: only the box and the side of the backdrop are checked, the brightness is free (a white cap on a green ball)
    Bitmap ball = MakeBitmap(64, 64);
    FillRect(ball, 1, 1, 61, 61, 60, 160, 20, 255);
    const Ink ball_ink = MeasureOriginal(ball, kDark);
    Bitmap cap_white = MakeBitmap(64, 64);
    FillRect(cap_white, 3, 3, 60, 60, 255, 255, 255, 255);
    const FitCheck solid = CheckFit(ball_ink, cap_white, kDark);
    CHECK(solid.look == Look::Solid && solid.box_ok && solid.tone_ok && solid.ok());
    CHECK(solid.ratio() > 1.2);  // not within 20%, and not asked to be
    Bitmap one_over = MakeBitmap(64, 64);
    FillRect(one_over, 0, 0, 62, 62, 255, 255, 255, 255);
    CHECK(CheckFit(ball_ink, one_over, kDark).box_ok);  // box 0..62 against 1..61: the one pixel of slack
    Bitmap two_over = MakeBitmap(64, 64);
    FillRect(two_over, 0, 0, 63, 63, 255, 255, 255, 255);
    CHECK(!CheckFit(ball_ink, two_over, kDark).box_ok);  // box 0..63: two pixels over on the far side
    Bitmap dark_cap = MakeBitmap(64, 64);
    FillRect(dark_cap, 3, 3, 60, 60, 4, 4, 4, 255);
    CHECK(!CheckFit(ball_ink, dark_cap, kDark).tone_ok);  // black on a dark bar: on the other side of it from the ball
}

void TestSlotBackdrops() {
    for (int i = 0; i < kSlotCount; ++i) {
        if (Slot(i) == Slot::Phone) continue;
        CHECK(kSlots[i].backdrop == kDarkBackdrop);  // every prompt bar is dark
    }
    CHECK(Info(Slot::Phone).backdrop == kPhoneBackdrop && kPhoneBackdrop > 100.0 && kDarkBackdrop < 50.0);
    CHECK(ShapeOf(ArtKind::KeyCap) == Shape::Cap && ShapeOf(ArtKind::File) == Shape::Pictogram && ShapeOf(ArtKind::GameBitmap) == Shape::Pictogram);
}

void TestPhotoMousePrompt() {
    PhotoMouseSlot slot;
    int paints = 0, restores = 0;
    bool paint_ok = true, restore_ok = true;
    auto paint = [&](bool) { ++paints; return paint_ok; };
    auto restore = [&] { ++restores; return restore_ok; };
    auto choose = [&](bool photo, bool keyboard, bool enabled, bool ready) {
        return slot.Select(photo, keyboard, enabled, ready, paint, restore);
    };
    CHECK(PhotoRotatePairIndex(false) == 3 && PhotoRotatePairIndex(true) == 4);
    CHECK(PhotoZoomPairIndex(false) == 4 && PhotoZoomPairIndex(true) == 5);
    CHECK(PhotoPanPairIndex(false) == 5 && PhotoPanPairIndex(true) == 6);
    int16_t px = 0, py = 0;
    PhotoPanAxes(false, true, false, false, px, py); CHECK(px == 32767 && py == 0);
    PhotoPanAxes(true, false, true, false, px, py); CHECK(px == -32767 && py == 32767);
    PhotoPanAxes(true, true, false, true, px, py); CHECK(px == 0 && py == -32767);
    CHECK(PhotoKeyZoom(true, false) == 1 && PhotoKeyZoom(false, true) == -1 && PhotoKeyZoom(false, false) == 0);
    CHECK(choose(false, true, true, true).rotate == 15 && paints == 0);
    CHECK(choose(true, false, true, true).zoom == 0 && paints == 0);
    CHECK(choose(true, true, true, false).rotate == 15 && paints == 0);
    paint_ok = false;
    CHECK(choose(true, true, true, true).zoom == 0);
    paint_ok = true;
    CHECK(choose(true, true, true, true).rotate == 5);
    CHECK(choose(true, true, true, true).zoom == 6);
    CHECK(choose(true, true, true, true).pan == 7);
    CHECK(choose(true, true, false, true).rotate == 15);
    CHECK(choose(true, true, false, true).zoom == 6);
    CHECK(choose(true, true, false, true).pan == 7);
    restore_ok = false;
    CHECK(choose(true, false, true, true).zoom == 0);
    CHECK(choose(true, false, true, true).pan == 0);
    restore_ok = true;
    CHECK(choose(true, false, true, true).rotate == 15);
    CHECK(choose(true, true, true, true).rotate == 5);
    CHECK(choose(false, true, true, true).zoom == 0);
}

void TestVinylPages() {
    CHECK(VinylCameraHeld(VinylPage::Edit) && VinylCameraHeld(VinylPage::Shapes));
    CHECK(!VinylCameraHeld(VinylPage::Layers) && !VinylCameraHeld(VinylPage::None));
    CHECK(VinylStickPressed(VinylPage::Layers, true) && !VinylStickPressed(VinylPage::Layers, false));
    for (VinylPage page : {VinylPage::None, VinylPage::Edit, VinylPage::Shapes}) CHECK(!VinylStickPressed(page, true));
}

// The movie writes "LS" across texels 39 to 92 of the stick's 128x64 picture: no cap may reach under it, or out of it.
void TestStickCapBoxes() {
    for (size_t count : {1u, 2u, 4u}) {
        const auto boxes = StickCapBoxes(count, 128, 64);
        CHECK(boxes.size() == count);
        for (const CapBox& b : boxes) CHECK((b.x + b.w <= 39 || b.x >= 92) && b.x >= 0 && b.y >= 0 && b.x + b.w <= 128 && b.y + b.h <= 64 && b.w >= 30 && b.h >= 30);
    }
    CHECK(StickCapBoxes(3, 128, 64).empty());
    // What reaches the texture: nothing under the movie's "LS" (x 39..91), a lone cap still in the right strip.
    Bitmap cap = MakeBitmap(32, 32);
    for (size_t p = 0; p < cap.rgba.size(); ++p) cap.rgba[p] = 255;
    Ink original;
    original.box = {39, 8, 91, 55};
    original.luma = 255.0;
    for (size_t count : {1u, 2u, 4u}) {
        const Bitmap picture = ComposeStickCaps(std::vector<Bitmap>(count, cap), 128, 64);
        const Fitted fitted = FitPromptArt("stick_keys:x", picture, Shape::Cap, original, kDarkBackdrop, 128, 64);
        CHECK(fitted.bitmap.width == 128 && fitted.bitmap.height == 64);
        if (fitted.bitmap.rgba.size() != 128u * 64u * 4u) continue;
        int under = 0, left = 0, right = 0;
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 128; ++x)
                if (fitted.bitmap.rgba[size_t(y * 128 + x) * 4 + 3] > 0) ++(x < 39 ? left : x < 92 ? under : right);
        CHECK(under == 0 && right > 0 && (count == 1 ? left == 0 : left > 0));
    }
    CHECK(ComposeStickCaps({cap, cap, cap}, 128, 64).empty());
}

// The replay viewer reads Accept, Back and Start at once: no key is two of them there.
void TestReplayPage() {
    const std::string accept = "Return,Space", start = "Return,Escape", back = "Escape,Backspace";
    // Space pauses and resumes, Enter and Esc open the menu (Esc is the one shown), Backspace advances the frame.
    CHECK(ReplayAcceptKeys(accept, start) == "Space");
    CHECK(ReplayBackKeys(back, start) == "Backspace");
    CHECK(ReplayMenuKeys(start, accept) == "Escape");
    CHECK(ReplayAcceptKeys("return, P", "Return") == "P");
    CHECK(ReplayBackKeys("Backspace", start) == "Backspace");
    // Nothing left: the player's own list stays.
    CHECK(ReplayAcceptKeys("Return", start) == "Return");
    CHECK(ReplayBackKeys("Escape", start) == "Escape");
    const std::vector<std::pair<Slot, std::string>> none;
    const auto art = [&](Context ctx, Slot slot) {
        return Decide(Family::Keyboard, ctx, slot, none, [](const std::string&) { return false; }, [](const std::string&) { return true; },
                      [](std::string_view) { return std::string("Return"); });
    };
    CHECK(art(Context::Replay, Slot::Start).id == "replay_start" && art(Context::Replay, Slot::B).id == "replay_back");
    CHECK(art(Context::Replay, Slot::A).id == "replay_accept" && art(Context::Menu, Slot::Start).id == "Return");
    CHECK(art(Context::Replay, Slot::StickCap).id == "stick_sides" && art(Context::Menu, Slot::StickCap).kind == ArtKind::Original);
}

// A form alone over the road names the driving key; its accept and back stay the menu's. With a message box up the keys are the menu's.
void TestRoadMessage() {
    UiSignals form, box, screen;
    form.form = true;
    box.layer = true;
    screen.form = screen.movie = true;
    CHECK(RoadMessageUp(true, form, false, "") && RoadMessageUp(true, form, false, "HUDMOVIE"));
    UiSignals both = box, view = form;
    both.form = true;
    view.view = true;
    CHECK(!RoadMessageUp(true, box, false, "HUDMOVIE") && !RoadMessageUp(true, both, false, "") && !RoadMessageUp(true, view, false, ""));
    // The box itself: up over the running road, whatever form is under it; not on a screen, a pause, the phone or the car view.
    UiSignals album = box, garage = box;
    album.movie = true;
    garage.view = true;
    CHECK(RoadBoxUp(true, box, false, "") && RoadBoxUp(true, both, false, "HUDMOVIE") && !RoadBoxUp(true, form, false, ""));
    CHECK(!RoadBoxUp(true, box, true, "") && !RoadBoxUp(false, box, false, "") && !RoadBoxUp(true, album, false, "") && !RoadBoxUp(true, garage, false, ""));
    CHECK(!RoadBoxUp(true, box, false, "SIDEKICKMOVIE"));
    // There the handbrake does not accept: the other accept keys stay, and a list of the handbrake alone stays whole.
    CHECK(KeysWithout("Return,Space", "Space") == "Return" && KeysWithout("Space", "Space") == "Space");
    CHECK(!RoadMessageUp(true, form, false, "SIDEKICKMOVIE"));
    CHECK(!RoadMessageUp(true, form, true, "") && !RoadMessageUp(false, form, false, ""));
    CHECK(!RoadMessageUp(true, screen, false, "") && !RoadMessageUp(true, UiSignals{}, false, ""));
    CHECK(KeyCvars(Slot::Back, Context::RoadMessage)[0] == "kb_drive_map");
    const auto first = [](Context ctx, Slot slot) { return std::string(KeyCvars(slot, ctx)[0]); };
    CHECK(first(Context::RoadMessage, Slot::Y) == first(Context::Drive, Slot::Y) && first(Context::RoadMessage, Slot::Y) != "kb_ui_y");
    CHECK(first(Context::RoadMessage, Slot::A) == "kb_ui_accept" && first(Context::RoadMessage, Slot::B) == "kb_ui_back");
    CHECK(first(Context::Menu, Slot::Y) == "kb_ui_y");
}

void TestVinylStickAxes() {
    int16_t x = 0, y = 0;
    VinylStickAxes(false, false, false, false, 0.0f, x, y); CHECK(x == 0 && y == 0);
    // A new press is part of the way, a held one reaches the end, and stays there.
    VinylStickAxes(false, true, false, false, 0.0f, x, y); CHECK(x == 19660 && y == 0);
    VinylStickAxes(false, true, false, false, kVinylFullPushSeconds, x, y); CHECK(x == 32767 && y == 0);
    VinylStickAxes(true, false, true, false, 5.0f, x, y); CHECK(x == -32767 && y == 32767);
    VinylStickAxes(false, false, false, true, 0.0f, x, y); CHECK(x == 0 && y == -19660);
    VinylStickAxes(true, true, true, false, 0.0f, x, y); CHECK(x == 0 && y == 19660);
}

void TestAirLean() {
    using larecomp::slip::AirborneFrom;
    using larecomp::slip::AirLean;
    CHECK(!AirborneFrom(0, 0) && !AirborneFrom(1, 0) && !AirborneFrom(4, 1));
    CHECK(AirborneFrom(2, 0) && AirborneFrom(4, 0));
    // Only in the air with weight transfer held.
    CHECK(AirLean(true, true, true, false) == 1 && AirLean(true, true, false, true) == -1);
    CHECK(AirLean(true, false, true, false) == 0 && AirLean(true, false, false, true) == 0);
    CHECK(AirLean(false, true, true, false) == 0 && AirLean(true, true, true, true) == 0 && AirLean(true, true, false, false) == 0);
}

void TestFreshHold() {
    FreshHold h;
    CHECK(h.Step(8, false) == 8);
    // A new page: what is down does nothing until it is let go, a new direction works.
    CHECK(h.Step(8, true) == 0);
    CHECK(h.Step(9, false) == 1);
    CHECK(h.Step(1, false) == 1);
    CHECK(h.Step(9, false) == 9);
}

void TestCameraHeightHold() {
    CameraHeightHold h;
    CHECK(h.At(false, false, 1000) == 0);
    CHECK(h.At(true, false, 1000) == 1 && h.At(false, true, 1000) == -1 && h.At(true, true, 1000) == 0);
    h.Notch(1, 1000);
    CHECK(h.At(false, false, 1000 + kCameraNotchMs - 1) == 1 && h.At(false, false, 1000 + kCameraNotchMs) == 0);
    h.Notch(1, 2000);
    h.Notch(1, 2010);
    CHECK(h.At(false, false, 2000 + 2 * kCameraNotchMs - 1) == 1 && h.At(false, false, 2000 + 2 * kCameraNotchMs) == 0);
    for (int i = 0; i < 20; ++i) h.Notch(1, 3000);
    CHECK(h.At(false, false, 3000 + kCameraNotchCapMs - 1) == 1 && h.At(false, false, 3000 + kCameraNotchCapMs) == 0);
    h.Notch(1, 4000);
    h.Notch(-1, 4010);
    CHECK(h.At(false, false, 4010 + kCameraNotchMs - 1) == -1 && h.At(false, false, 4010 + kCameraNotchMs) == 0);
}

void TestPhotoKeyRouting() {
    const std::vector<uint8_t> up{0x21}, down{0x22}, z{0x5A}, x{0x58};
    const PhotoKeyRouting v = PhotoKeyRoutingForLists(up, down);
    CHECK(v.swap_default_zoom && v.suppress_pan_nav && v.suppress_zoom_nav);
    const PhotoKeyRouting both = PhotoKeyRoutingForLists(z, x);
    CHECK(!both.swap_default_zoom && both.suppress_pan_nav && !both.suppress_zoom_nav);
    CHECK(!PhotoKeyRoutingForLists(z, down).swap_default_zoom);
    CHECK(!PhotoKeyRoutingForLists(up, x).swap_default_zoom);
    CHECK(!PhotoKeyRoutingForLists({0x21, 0x51}, down).swap_default_zoom);
    CHECK(!PhotoKeyRoutingForLists({}, down).swap_default_zoom);
    CHECK(PhotoSuppressesNav(true, PhotoNavKey::Pan, both) &&
          !PhotoSuppressesNav(true, PhotoNavKey::ZoomTrigger, both));
    CHECK(PhotoSuppressesNav(true, PhotoNavKey::ZoomTrigger, v) &&
          !PhotoSuppressesNav(false, PhotoNavKey::Pan, v));
}

void TestMapKeyPan() {
    using namespace larecomp::mapmouse;
    using Lists = std::array<std::vector<uint8_t>, 4>;
    const uint8_t kUp = 0x26, kDown = 0x28, kLeft = 0x25, kRight = 0x27;
    const Lists defaults = {{{kUp, 'W'}, {kDown, 'S'}, {kLeft, 'A'}, {kRight, 'D'}}};
    const std::vector<uint8_t> others = {0x0D, 0x20, 0x1B, 'X', 'Y', 'Q', 'E', 'M'};
    using Pans = std::array<bool, 4>;
    CHECK(MapPanLetters(defaults, others) == (Pans{true, true, true, true}));
    // A letter with another job keeps it: another menu key, the map key, another direction.
    CHECK(MapPanLetters(defaults, {'W'}) == (Pans{false, true, true, true}));
    CHECK(MapPanLetters(defaults, {'D', 'S'}) == (Pans{true, false, true, false}));
    CHECK(MapPanLetters({{{'E'}, {'D'}, {'S'}, {'F'}}}, {}) == (Pans{true, false, true, false}));
    // A letter that is the only key of its direction stays that direction.
    CHECK(MapPanLetters({{{'W'}, {kDown, 'S'}, {'A'}, {kRight, 'D'}}}, {}) == (Pans{false, true, false, true}));
    // Menu keys moved off the letters leave all four free.
    CHECK(MapPanLetters({{{kUp, 'I'}, {kDown, 'K'}, {kLeft, 'J'}, {kRight, 'L'}}}, {}) == (Pans{true, true, true, true}));

    MapPanStick s = MapPanStickFor(true, false, false, false);
    CHECK(s.x == 0 && s.y == 32767);
    s = MapPanStickFor(false, true, false, false);
    CHECK(s.x == 0 && s.y == -32767);
    s = MapPanStickFor(false, false, true, false);
    CHECK(s.x == -32767 && s.y == 0);
    s = MapPanStickFor(true, false, false, true);
    CHECK(s.x == 23170 && s.y == 23170);
    s = MapPanStickFor(true, true, true, true);
    CHECK(s.x == 0 && s.y == 0);

    // Gas held on the way into the map does not pan until released; a key pressed on the map pans while held.
    MapPanArm arm;
    const Pans w{true, false, false, false}, wd{true, false, false, true}, none{};
    CHECK(arm.Step(false, w) == none);
    CHECK(arm.Step(true, w) == none);
    CHECK(arm.Step(true, wd) == (Pans{false, false, false, true}));
    CHECK(arm.Step(true, none) == none);
    CHECK(arm.Step(true, w) == w);
    CHECK(arm.Step(true, w) == w);
    CHECK(arm.Step(false, w) == none);

    // The keys' stick stays ignored for a few ticks after release, then a pad's stick counts again.
    MapKeyPanTail tail;
    CHECK(!tail.Step(false));
    CHECK(tail.Step(true));
    for (int i = 1; i < MapKeyPanTail::kTicks; ++i) CHECK(tail.Step(false));
    CHECK(!tail.Step(false));
}

void TestMapMouseOwnership() {
    using namespace larecomp::mapmouse;
    CHECK(!MapNavTakesSelection(false, 0, 0, 0));
    CHECK(MapNavTakesSelection(true, 0, 0, 0));
    for (const uint32_t bit : {0x1000u, 0x4000u, 0x8000u, 0x2000u})
        CHECK(MapNavTakesSelection(false, bit, 0, 0));
    const uint32_t other = 0x40u | 0x20u | 0x80u | 0x10u | 0x04u | 0x08u | 0x01u | 0x02u | 0x800u | 0x100u;
    CHECK(!MapNavTakesSelection(false, other, 0, 0));  // Accept, Back and zoom keys do not take it back
    CHECK(MapNavTakesSelection(false, 0, 0.3f, 0) && !MapNavTakesSelection(false, 0, 0.1f, 0.1f));
    CHECK(MapNavTakesSelection(false, 0, 0, 0, 0, 0.3f) && !MapNavTakesSelection(false, 0, 0, 0, 0.1f, 0.1f));
    CHECK(!MapOwnershipAfter(true, false, true) && !MapOwnershipAfter(false, false, true));
    CHECK(MapOwnershipAfter(false, true, false) && MapOwnershipAfter(true, true, false));
    CHECK(MapOwnershipAfter(true, false, false) && !MapOwnershipAfter(true, true, true));
}

void TestMapMouseEdgesAndTargets() {
    using namespace larecomp::mapmouse;
    // The cursor stays inside the picture, the same rim across and down, at every shape of frame.
    for (const auto [w, h] : {std::pair<uint32_t, uint32_t>{1920, 1080}, {2560, 1080}, {3840, 1080}, {1920, 1200}, {1440, 1080}, {1280, 800}}) {
        const int32_t rim = int32_t(float(h) * kMapCursorRim), band = int32_t(float(h) * kMapEdgeBand);
        const MapPoint low = MapVisiblePointer(-500, -500, w, h), high = MapVisiblePointer(100000, 100000, w, h);
        CHECK(low.x == rim && low.y == rim && high.x == int32_t(w) - 1 - rim && high.y == int32_t(h) - 1 - rim);
        const MapPoint mid = MapVisiblePointer(int32_t(w) / 2, int32_t(h) / 3, w, h);
        CHECK(mid.x == int32_t(w) / 2 && mid.y == int32_t(h) / 3);
        // The edge bands: nothing just inside them, one direction at each edge, a unit diagonal in a corner.
        const int32_t cx = int32_t(w) / 2, cy = int32_t(h) / 2, right = int32_t(w) - 1, bottom = int32_t(h) - 1;
        CHECK(MapEdgePan(cx, cy, w, h).x == 0 && MapEdgePan(cx, cy, w, h).z == 0);
        CHECK(MapEdgePan(band, band, w, h).x == 0 && MapEdgePan(band, band, w, h).z == 0);
        CHECK(MapEdgePan(right - band, bottom - band, w, h).x == 0 && MapEdgePan(right - band, bottom - band, w, h).z == 0);
        CHECK(MapEdgePan(band - 1, cy, w, h).x == -1 && MapEdgePan(band - 1, cy, w, h).z == 0);
        CHECK(MapEdgePan(right - band + 1, cy, w, h).x == 1);
        CHECK(MapEdgePan(cx, 0, w, h).z == -1 && MapEdgePan(cx, bottom, w, h).z == 1);
        const MapPanDir corner = MapEdgePan(right, 0, w, h);
        CHECK(corner.x > 0.70f && corner.x < 0.71f && corner.z < -0.70f && corner.z > -0.71f);
    }
    CHECK(MapEdgePanAllowed(true, true, true, true, true, false));
    CHECK(!MapEdgePanAllowed(false, true, true, true, true, false));  // a pad or the keys drive the map
    CHECK(!MapEdgePanAllowed(true, false, true, true, true, false));  // the mouse has not moved since the map opened
    CHECK(!MapEdgePanAllowed(true, true, false, true, true, false));  // the window lost focus
    CHECK(!MapEdgePanAllowed(true, true, true, false, true, false));  // the pointer left the window
    CHECK(!MapEdgePanAllowed(true, true, true, true, false, false));  // the pointer is in a black bar
    CHECK(!MapEdgePanAllowed(true, true, true, true, true, true));
    // By time, at the pace of a stick held all the way, whatever the map's zoom has made the cursor's speed.
    for (const float speed : {2.0f, 40.0f, 300.0f}) {
        const float slow = 30 * MapPanDistance(1.0f, speed, 1.0f / 30.0f), fast = 144 * MapPanDistance(1.0f, speed, 1.0f / 144.0f);
        CHECK(slow > speed * 24.9f && slow < speed * 25.1f && fast > speed * 24.9f && fast < speed * 25.1f);
    }
    CHECK(MapCursorStillBehind(1000, 424));
    CHECK(!MapCursorStillBehind(424, 0) && !MapCursorStillBehind(424, 424) && !MapCursorStillBehind(424, 423.8f));

    MapHoverTick tick;
    CHECK(!tick.Step(0));
    CHECK(tick.Step(7));                   // comes onto a target
    CHECK(!tick.Step(7) && !tick.Step(7));  // moves about on it
    CHECK(tick.Step(9));                   // straight onto the next
    CHECK(!tick.Step(0) && tick.Step(9));  // leaves and comes back
    tick.Reset();
    CHECK(tick.Step(9));

    CHECK(MapClickAccepts(true, true, false, false));
    CHECK(!MapClickAccepts(false, true, false, false) && !MapClickAccepts(true, false, false, false));
    CHECK(!MapClickAccepts(true, true, true, false) && !MapClickAccepts(true, true, false, true));
}

// The GPS map in a race draws no cursor and keeps the view's controls; a cursor taken from the full map keeps the map shut.
void TestMapGate() {
    using namespace larecomp::mapmouse;
    MapGate race;
    for (uint32_t i = 0; i < kMapCursorlessTicks; ++i) CHECK(!race.Step(true, false, true).view);
    CHECK(race.Step(true, false, true).view && !race.Step(true, false, true).cursor);
    CHECK(!race.Step(false, false, true).view);  // closed, or a screen in front of it
    CHECK(!race.Step(true, false, true).view);   // and it waits again
    race.Closed();
    CHECK(!race.Step(true, false, false).view);

    // What such a map leaves unwritten does not claim the map or lift its ground to the camera.
    CHECK(MapViewAxis(false, -431602080.0f) == 0.0f && MapViewAxis(true, 0.5f) == 0.5f);
    // The edge pans at the game's own speed, and at one that fits the zoom where the game has left none.
    CHECK(MapPanSpeed(120.0f, 9000.0f) == 120.0f && MapPanSpeed(20.0f, 850.0f) == 20.0f);
    for (const float field : {0.0f, -431602080.0f, -1.0f, 4.0e8f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        const float high = MapPanSpeed(field, 9000.0f), low = MapPanSpeed(field, 850.0f);
        CHECK(high > low && low > 0.0f && high * 25.0f < 9000.0f);
    }
    CHECK(MapPlaneHeight(false, 9000.0f) == 0.0f && MapPlaneHeight(true, 12.0f) == 12.0f);

    MapGate full;
    CHECK(!full.Step(true, false, true).view);  // the cursor comes up after the input does
    CHECK(full.Step(true, true, true).view && full.Step(true, true, true).cursor);
    for (uint32_t i = 0; i < 2 * kMapCursorlessTicks; ++i) CHECK(!full.Step(true, false, true).view);
    CHECK(full.Step(true, true, true).cursor);
    CHECK(!full.Step(true, true, false).view);
    full.Closed();
    for (uint32_t i = 0; i < kMapCursorlessTicks; ++i) full.Step(true, false, true);
    CHECK(full.Step(true, false, true).view);  // the next map it shows has no cursor
}

void TestMapMouseSinceOpen() {
    using namespace larecomp::mapmouse;
    // Moved and clicked while driving and in the pause menu, then the map opens: none of it is the map's.
    MapMouseSinceOpen seen;
    seen.Closed(40, 30, 3, 1);
    MapMouseNews news = seen.Step(40, 30, 3, 1, true);
    CHECK(!news.event && !news.click && !news.moved_on_map);
    // Then the mouse moves: it claims the map, once per movement, and may pan from then on.
    news = seen.Step(41, 31, 3, 1, true);
    CHECK(news.event && news.moved_on_map && !news.click);
    news = seen.Step(41, 31, 3, 1, true);
    CHECK(!news.event && news.moved_on_map);
    // A click, seen once.
    CHECK(seen.Step(43, 31, 4, 1, true).click);
    CHECK(!seen.Step(43, 31, 4, 1, true).click);
    // The click that brings the window to the front does not select, whether or not the map ticked while it was away.
    CHECK(!seen.Step(45, 31, 5, 2, true).click);
    seen.Step(45, 31, 5, 2, false);
    CHECK(!seen.Step(47, 31, 6, 2, true).click);
    CHECK(seen.Step(49, 31, 7, 2, true).click);
    // Closed again: the movement that was made on the map is forgotten.
    seen.Closed(60, 50, 9, 2);
    news = seen.Step(60, 50, 9, 2, true);
    CHECK(!news.event && !news.moved_on_map && !news.click);

    // A view that looks down and forward: wider at the top of the picture than at the bottom.
    const std::array<MapWorldPoint, 4> view{{{-100, -80}, {100, -80}, {60, 40}, {-60, 40}}};
    CHECK(MapInView({0, 0}, view) && MapInView({95, -78}, view) && MapInView({-55, 38}, view));
    CHECK(!MapInView({95, 35}, view) && !MapInView({0, 60}, view) && !MapInView({0, -90}, view) && !MapInView({-120, -70}, view));
    const std::array<MapWorldPoint, 4> reversed{view[3], view[2], view[1], view[0]};
    CHECK(MapInView({0, 0}, reversed) && !MapInView({0, 60}, reversed));
}

// Photo mode's Pan, Zoom and Rotate prompts are made of pictures in src/keycaps: each must be there at the prompt's 64x64.
void TestCameraPromptPictures() {
    const auto folder = std::filesystem::path(__FILE__).parent_path() / "../../keycaps";
    for (const char* name : {"mouse_drag", "mouse_wheel", "w", "a", "s", "d"}) {
        std::ifstream file(folder / (std::string(name) + ".png"), std::ios::binary);
        std::array<char, 24> head{};
        file.read(head.data(), head.size());
        // PNG signature, then IHDR with the width and height as big-endian words at bytes 16 and 20.
        CHECK(file && std::string_view(head.data() + 1, 3) == "PNG");
        CHECK(head[19] == 64 && head[23] == 64 && head[18] == 0 && head[22] == 0);
    }
}

// The replay page gives Accept, Back and Start a key each (ReplayAcceptKeys and the others): every row of its legend needs a picture for that key, or it draws a blank square.
void TestReplayKeyPictures() {
    const auto folder = std::filesystem::path(__FILE__).parent_path() / "../../keycaps";
    const std::string accept = "Return,Space", back = "Escape,Backspace", start = "Return,Escape";  // the shipped defaults
    for (const std::string& list : {ReplayAcceptKeys(accept, start), ReplayBackKeys(back, start), ReplayMenuKeys(start, accept)}) {
        std::string stem = list.substr(0, list.find(','));
        for (char& c : stem) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const char* suffix : {".png", "_w.png"}) CHECK(std::filesystem::exists(folder / (stem + suffix)));
    }
}

// The stick press a key stands in for (camera_prompt_core.h StickPressHold), with a pad read every 16 ms and the key's state given before each.
void TestStickPressHold() {
    // Presses as [from, to) in ms; the result is each stretch of reads that saw the stick down, as its start and length in ms.
    auto run = [](std::vector<std::pair<int, int>> taps, int step = 16) {
        StickPressHold hold;
        std::vector<std::pair<int, int>> seen;
        bool was = false;
        for (int t = 0; t < 4000; t += step) {
            uint64_t order = 0;
            for (size_t i = 0; i < taps.size(); ++i)
                if (t >= taps[i].first && t < taps[i].second) order = i + 1;
            hold.Key(order != 0, order);
            const bool down = hold.Read(t);
            if (down && !was) seen.push_back({t, 0});
            if (!down && was) seen.back().second = t - seen.back().first;
            was = down;
        }
        return seen;
    };
    const auto tap = run({{0, 60}});
    CHECK(tap.size() == 1 && tap[0].second >= kStickPressMs && tap[0].second < kStickPressMs + 32);
    const auto held = run({{0, 1500}});
    CHECK(held.size() == 1 && held[0].second >= 1500 && held[0].second < 1532);
    const auto two = run({{0, 60}, {160, 220}});
    CHECK(two.size() == 2 && two[0].second >= kStickPressMs && two[1].first - (two[0].first + two[0].second) >= kStickReleaseMs &&
          two[1].second >= kStickPressMs);
    // A slow game: the reads count as well as the time.
    const auto slow = run({{0, 200}}, 100);
    CHECK(slow.size() == 1 && slow[0].second >= kStickPressReads * 100);
    StickPressHold left;
    left.Key(true, 1);
    CHECK(left.Read(0));
    left.Drop();
    CHECK(!left.Read(16));
    left.Key(true, 1);
    CHECK(!left.Read(32));
}

int main() {
    TestPromptPictures();
    TestSlotTables();
    TestCameraPromptPictures();
    TestReplayKeyPictures();
    TestStickPressHold();
    TestContext();
  TestSteeringStopped();
    TestUiSignals();
    TestKeyCvars();
    TestPickKey();
    TestXbox();
    TestKeyboardContexts();
    TestContextFollowsLive();
    TestPlayStation();
    TestPsOverride();
    TestArtIdentity();
    TestDecodeFlatBlocks();
    TestDecodeIndices();
    TestDecodeSurface();
    TestInkMeasure();
    TestInkColoursAsEncoded();
    TestBoxWithin();
    TestFitSize();
    TestResample();
    TestStrokeWidth();
    TestDrawRingAndDilate();
    TestFitSolid();
    TestFitLineOnThePhone();
    TestLineArtKeepsTheOriginalsEncoding();
    TestCheckFitCatchesTheFirstRun();
    TestSlotBackdrops();
    TestPhotoKeyRouting();
    TestVinylPages();
    TestStickCapBoxes();
    TestReplayPage();
    TestRoadMessage();
    TestVinylStickAxes();
    TestAirLean();
    TestFreshHold();
    TestCameraHeightHold();
    TestMapMouseOwnership();
    TestMapMouseEdgesAndTargets();
    TestMapGate();
    TestMapMouseSinceOpen();
    TestMapKeyPan();
    TestPhotoMousePrompt();
    std::printf("prompt_glyphs_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

#pragma once
//
// Button prompts that follow the device, live, on every screen. The pure part: which art goes into which glyph
// bitmap, for which glyph family and which context, and how the game's own PlayStation bitmaps are read back. No game memory, no
// files and no cvar is touched here (keyboard_native.cpp does the painting); the unit test is prompt_glyphs_test.cpp.
//
// WHY PAINTING AND NOT THE `platform` FLAG: flipping the movies' platform flag does not change a prompt that is already on
// screen (the garage menu and a pop-up showed 0.00% change), but painting over the glyph bitmaps in the texture dictionary changes every
// screen on the next frame (the texture cache is write-watched: LIVE, 0.36% of the band). So the flag is pinned to Xbox (0), every
// movie draws the Xbox bitmaps, and what those bitmaps hold is the family's art:
//
//   Xbox         the game's own art, put back from the copy taken when the dictionary was scanned
//   PlayStation  the faces from the game's own PlayStation bitmaps (shared_24 cross, 13 circle, 15 square, 36 triangle: 32x32, scaled up to
//                the 64x64 slot); L1 R1 L2 R2, Options and Share from the game's own bitmaps when the table below names them, else from the
//                CC0 pictures shipped next to the key caps (src/keycaps/ps_*.png, Kenney's Input Prompts)
//   Keyboard     key caps (src/keycaps), the key of the menu's binding while a menu is open, of the driving binding on the road
//
// Slots are the Xbox bitmaps (keyboard_native.cpp kGlyphs lists the dictionary names of each, and the sizes): the movies hold separate copies
// of a glyph, so one slot is one or two dictionary textures.
//
// WHAT IS PAINTED, AND WHERE IN THE BITMAP: not the picture's own size. Every replacement is fitted into the ink box of the glyph it replaces and drawn in that glyph's tonal scheme (the
// rule, its numbers and its check: prompt_art.h), so a PlayStation or keyboard glyph takes the place of the Xbox one and no more, and on the Sidekick phone's light bar it is dark line art
// like the Xbox ring and arrow.
//

#include <cctype>
#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "input_state.h"
#include "prompt_art.h"

namespace larecomp::prompts {

using Family = larecomp::input::GlyphFamily;

enum class Slot : uint8_t { A, B, X, Y, LB, RB, LT, RT, Start, Back, Phone, Dpad, Stick, StickCap };
constexpr int kSlotCount = 14;

// What a slot's glyph sits on, as a luma (0..255): the prompt bars of the menus, the garage, the pop-ups and the map are dark; the Sidekick phone's bar is light grey. It is the surface the
// original's marks are read against (prompt_art.h, the ink of the rule): the phone's bitmap is a light disc with a dark rim and a dark arrow that the movie draws darkened, so its marks are far
// darker than the bar and the replacement keeps the glyph bitmap's ink colours and alpha. Other glyphs are light on a dark bar.
constexpr double kDarkBackdrop = 24.0;
constexpr double kPhoneBackdrop = 155.0;

struct SlotInfo {
  Slot slot;
  const char* name;
  uint32_t width;   // of the bitmap the movies draw it from
  uint32_t height;
  double backdrop;  // the luma of what it sits on
};

inline constexpr SlotInfo kSlots[kSlotCount] = {
    {Slot::A, "A", 64, 64, kDarkBackdrop},      {Slot::B, "B", 64, 64, kDarkBackdrop},       {Slot::X, "X", 64, 64, kDarkBackdrop},         {Slot::Y, "Y", 64, 64, kDarkBackdrop},
    {Slot::LB, "LB", 64, 64, kDarkBackdrop},    {Slot::RB, "RB", 64, 64, kDarkBackdrop},     {Slot::LT, "LT", 64, 64, kDarkBackdrop},       {Slot::RT, "RT", 64, 64, kDarkBackdrop},
    {Slot::Start, "Start", 64, 32, kDarkBackdrop}, {Slot::Back, "Back", 64, 32, kDarkBackdrop}, {Slot::Phone, "Phone", 64, 64, kPhoneBackdrop},
    {Slot::Dpad, "Dpad", 128, 128, kDarkBackdrop}, {Slot::Stick, "Stick", 128, 128, kDarkBackdrop},
    {Slot::StickCap, "StickCap", 128, 64, kDarkBackdrop},  // the stick seen from the side, under the movie's arrows
};

inline const SlotInfo& Info(Slot s) { return kSlots[size_t(s)]; }

inline bool SlotFromName(std::string_view name, Slot* out) {
  for (const SlotInfo& s : kSlots) {
    if (name.size() != std::char_traits<char>::length(s.name)) continue;
    bool same = true;
    for (size_t i = 0; i < name.size(); ++i) {
      const char a = name[i] >= 'a' && name[i] <= 'z' ? char(name[i] - 32) : name[i];
      const char b = s.name[i] >= 'a' && s.name[i] <= 'z' ? char(s.name[i] - 32) : s.name[i];
      same = same && a == b;
    }
    if (same) {
      *out = s.slot;
      return true;
    }
  }
  return false;
}

// ---- context: menu keys or driving keys --------------------------------------------------------------------------------------------

// VinylEdit: a menu where the direction keys are the left stick. VinylShapes and VinylLayers: the vinyl editor's shape list and layer
// list, menus whose stick pictures carry keys. Album: the menu's keys, with arrow caps on the direction pad pictures.
enum class Context : uint8_t { Menu, Drive, Map, VinylEdit, Album, VinylShapes, VinylLayers, Replay, RoadMessage };

// The keyboard's prompts show the key of the menu while a menu (a pause menu, a garage, a message box) is open, and before the game is entered (the title and the sign-in:
// the mapper that answers there is the menu's); on the road they show the driving key. The pad is the same in both.
inline Context ContextFor(bool game_entered, bool menu_open) { return (game_entered && !menu_open) ? Context::Drive : Context::Menu; }

// "A menu is open" is not one fact in this game. The first P4 run (2026-11-15) showed it: the pause menu is an mcForm on mcMainForm's open-form stack, but the garage's menu, its EXIT
// question and the full map are not on that stack at all, and the keyboard's prompts there were the driving keys (CAPS for B, S / W for the zoom) while the screens answer to the menu's
// keys. Independent facts are read from the game (keyboard_native.cpp UiSignalsOf), and any one of them makes the context the menu's:
//
//   form    the open-form stack of mcMainForm is not empty (the pause menu and every list screen made from mcPerspectiveForm: OPTIONS, CONTROLLER ...)
//   movie   FlashNavigator's current movie is set. The UI statechart's `movie` command (the log's `[flash-cmd] type=3 'NAME'`) selects the movie a screen draws into and stores it at
//           navigator + 263952 (sub_8221EEC0: the name "NULL" clears it, any other name is looked up in the movie map): PAUSEMOVIE, GARAGEMOVIE, NAVSYSMOVIE (the full map) ... and
//           `NULL` again on ENTERNORMAL, the road. The garage, the EXIT question inside it (the same movie), the map and every other statechart screen are covered by this one, with no
//           list of names to keep up to date. A name that starts with HUD or SIDEKICK is the road's own (kRoadMoviePrefixes) and does not count.
//   view    the garage's free car view (the statechart state GarageSpinMode) owns the whole screen and selects no movie. Without this fact it is taken for the road, and its BACK prompt shows the driving key of B (Ctrl) where only the menu's (Esc) leaves it
//   layer   FlashNavigator's FIFO of modal message boxes is not empty (navigator + 263992: a pop-up that takes the input before anything else)
//
// Not on the list on purpose: the Sidekick phone. Its message comes over the road and does not stop the driving; its one button is answered through the menu's mapper (the Back /
// Select key), so its glyph shows kb_ui_select in both contexts (kMenuCvar / kRoadCvar below) and the road's context stays the road's.
struct UiSignals {
  bool form = false;
  bool movie = false;
  bool layer = false;
  bool view = false;
  bool any() const { return form || movie || layer || view; }
  bool operator==(const UiSignals& o) const { return form == o.form && movie == o.movie && layer == o.layer && view == o.view; }
};

// The pause movie over a paused game is a menu for the keys even with no form open. A net page entered by a join is one: a key bound
// to both Start and Back (Esc) sent both there, which left the game paused with nothing on screen.
inline bool PausePageUp(bool paused, std::string_view movie_name) { return paused && movie_name == "PAUSEMOVIE"; }

inline Context ContextFor(bool game_entered, const UiSignals& ui) { return ContextFor(game_entered, ui.any()); }

// The full map is its own prompt context: its d-pad/stick CHANGE TARGET glyph is the only place the arrow-key cap art belongs.
// The pause form can remain underneath the map movie, so the map wins over form; a modal layer over it stays the menu's, and
// before the game is entered the menu's mapper answers.
inline Context ContextForScreen(bool game_entered, const UiSignals& ui, std::string_view movie_name) {
  if (!game_entered) return Context::Menu;
  // Photo mode, the album and its pages share this movie. Its slot picker is a modal layer, so the movie wins over the layer.
  if (ui.movie && movie_name == "PHOTOALBUMMOVIE") return Context::Album;
  if (ui.layer) return Context::Menu;
  if (ui.movie && movie_name == "NAVSYSMOVIE") return Context::Map;
  return ui.any() ? Context::Menu : Context::Drive;
}

// Does a screen stop the steering keys? Everything that makes the context the menu's or the map's does, but for two things that come over the road while
// the game runs: a message box and a form with no screen movie of its own (the first message of a new career is one). The tutorial hints are
// such messages: they are answered while the car is driven on. This is about steering only: the mouse goes by the context, so that a box can
// still be clicked.
inline bool ScreenStopsSteering(bool game_entered, UiSignals ui, bool paused, std::string_view movie_name) {
  if (game_entered && !paused) ui.layer = ui.form = false;
  return ContextForScreen(game_entered, ui, movie_name) != Context::Drive;
}

// Is something up over a road that runs? A screen of its own has a movie or is the garage's car view, and a pause stops the car. The phone
// comes over the road too, but it is worked like a menu.
inline bool OverRunningRoad(bool game_entered, UiSignals ui, bool paused, std::string_view movie_name) {
  return game_entered && !paused && !ui.movie && !ui.view && movie_name.substr(0, 8) != "SIDEKICK";
}
// A form alone over the road: the player is still driving, so the key pictures and the mouse stay the road's. With a message box up they are
// the menu's: the box is answered with the menu's keys or a click.
inline bool RoadMessageUp(bool game_entered, UiSignals ui, bool paused, std::string_view movie_name) {
  return ui.form && !ui.layer && OverRunningRoad(game_entered, ui, paused, movie_name);
}
// A message box waiting over the road while the steering keys still drive: a key that is also the handbrake must not answer it.
inline bool RoadBoxUp(bool game_entered, UiSignals ui, bool paused, std::string_view movie_name) {
  return ui.layer && OverRunningRoad(game_entered, ui, paused, movie_name);
}

// Does the key caps' context have to be painted again? Only the keyboard family has context-dependent art.
inline bool ContextNeedsRepaint(Family family, Context now, Context painted) {
  return family == Family::Keyboard && now != painted;
}

// A movie name that belongs to the road, not to a screen: HUDMOVIE and the like (FlashNavigator names HUDMOVIE in explicit commands, `type=1 'HUDMOVIE' 'playerlist'`; the HUD's two
// movies are HUDMAPMOVIE and the gauge) and the Sidekick phone, whose message comes over the road. None of them is a screen the keyboard has to leave the road for.
inline constexpr std::string_view kRoadMoviePrefixes[] = {"HUD", "SIDEKICK"};
inline bool IsRoadMovieName(std::string_view name) {
  for (std::string_view prefix : kRoadMoviePrefixes)
    if (name.size() >= prefix.size() && name.substr(0, prefix.size()) == prefix) return true;
  return false;
}

// The reason text of the log line and of the report: "form", "movie GARAGEMOVIE", "layer" joined by "+", "none" when nothing is open (the road).
inline std::string DescribeUi(const UiSignals& ui, std::string_view movie_name) {
  std::string out;
  auto add = [&](const std::string& part) {
    if (!out.empty()) out += '+';
    out += part;
  };
  if (ui.form) add("form");
  if (ui.movie) add(movie_name.empty() ? std::string("movie") : "movie " + std::string(movie_name));
  if (ui.layer) add("layer");
  if (ui.view) add("view");
  return out.empty() ? std::string("none") : out;
}

// The cvar that holds the key of a slot's prompt. The menu's table has a key for every slot (the Phone's accept is the Back button, so the phone shows the menu's Back key in
// both contexts: a Flash movie answers through the menu's mapper). The road's table has one for the buttons that do something on the road; an empty name or an empty value
// there means "the menu's key".
inline constexpr std::string_view kMenuCvar[kSlotCount] = {
    "kb_ui_accept", "kb_ui_back", "kb_ui_x", "kb_ui_y", "kb_ui_lb", "kb_ui_rb", "kb_ui_lt", "kb_ui_rt", "kb_ui_start", "kb_ui_select", "kb_ui_select", "kb_ui_up", "kb_ui_down", "kb_ui_up",
};  // StickCap is filled in by the painter (the VinylStick...Art rules)
inline constexpr std::string_view kRoadCvar[kSlotCount] = {
    "kb_drive_handbrake",  // A: the handbrake
    "kb_drive_weight",     // B: weight transfer
    "kb_drive_nitro",      // X: nitro
    "kb_drive_headlights", // Y: headlights
    "kb_drive_special",    // LB: the special ability
    "kb_drive_camera",     // RB: the camera
    "kb_drive_brake",      // LT: the brake
    "kb_drive_gas",        // RT: the gas
    "",                    // Start: the menu's Start key
    "kb_drive_map",        // Back: the map
    "",                    // Phone: the menu's Back key
    "", "", "",            // Dpad, Stick and StickCap: the direction keys
};

// The cvars to try, in order, for `slot` in `ctx`: at most two (the road's own, then the menu's).
inline std::array<std::string_view, 2> KeyCvars(Slot slot, Context ctx) {
  const std::string_view menu = kMenuCvar[size_t(slot)];
  const std::string_view road = kRoadCvar[size_t(slot)];
  if (ctx == Context::Drive && !road.empty()) return {road, menu};
  // A message or a hint over the road (a tutorial's "FLASH HEADLIGHTS"): the car is still driven, so the buttons that
  // drive or open the map show the driving key. A and B answer a message, and keep the menu's.
  if (ctx == Context::RoadMessage && !road.empty() &&
      (slot == Slot::X || slot == Slot::Y || slot == Slot::LB || slot == Slot::RB || slot == Slot::LT || slot == Slot::RT || slot == Slot::Back))
    return {road, menu};
  return {menu, std::string_view()};
}

// The first key of a binding list ("Return,Space") that has a cap, else the first key (drawn as the blank cap), else nothing (the art stays). `has_cap(name)` asks the folder.
template <class HasCap>
std::string PickKey(const std::vector<std::string>& keys, HasCap&& has_cap) {
  for (const std::string& k : keys)
    if (has_cap(k)) return k;
  return keys.empty() ? std::string() : keys.front();
}

// ---- the art of a slot ----------------------------------------------------------------------------------------------------------------------

enum class ArtKind : uint8_t { Original, GameBitmap, File, KeyCap };

struct Art {
  ArtKind kind = ArtKind::Original;
  std::string id;  // GameBitmap: the dictionary texture ("shared_24.dds"); File: the stem in the key cap folder ("ps_l1"); KeyCap: the key name ("Return")
  bool operator==(const Art& o) const { return kind == o.kind && id == o.id; }
  bool operator!=(const Art& o) const { return !(*this == o); }
};

inline std::string Describe(const Art& a) {
  switch (a.kind) {
    case ArtKind::Original: return "original";
    case ArtKind::GameBitmap: return "game:" + a.id;
    case ArtKind::File: return "file:" + a.id;
    case ArtKind::KeyCap: return "key:" + a.id;
  }
  return "?";
}

// What the source picture of an art is, for the fitting rule (prompt_art.h): a key cap is an opaque cap with dark lines; a shipped picture or one of the game's own bitmaps is a shape
// cut out of transparency. (Original is never fitted: it is put back as it was.)
inline Shape ShapeOf(ArtKind kind) { return kind == ArtKind::KeyCap ? Shape::Cap : Shape::Pictogram; }

// Where the PlayStation art of a slot comes from. `bitmap` = the game's own PlayStation bitmap in the dictionary (null = not identified yet); `file` = the stem of the picture
// shipped next to the key caps (Kenney's Input Prompts, CC0), used when the bitmap is not named or not in the dictionary. A 64x32 slot reads "<stem>_w.png" (the key caps' rule).
//
// The game supplies PlayStation art for the four face buttons only
// (shared_24 cross, 13 circle, 15 square, 36 triangle, 32x32: the ones keyboard_native.cpp has always used for the PlayStation iconIDs 50..53). It has NO PlayStation shoulder, trigger,
// Start or Back bitmap: the 3 unlisted 64x64 bitmaps (shared_8, 32, 34) and the 4 unlisted 64x32 ones (shared_5, 28, 54, 55) are other UI art (a grey ball, a grey tile, a race flag; a
// play arrow, two grey buttons, a curved arrow: kUnrelatedBitmaps lists them for the sheet), and the 128x128 ones are the d-pad (shared_27 and shared_35) and the stick (shared_50; the map's
// CHANGE TARGET prompt), with shared_30 a soft glow and shared_22 a padlock. So the shoulders, Options and Create are
// the shipped pictures in src\keycaps\ps_*.png, which is the right answer and not a stop-gap: L1 R1 L2 R2 are Kenney's Input Prompts (CC0) cut to the 64x64 slot; Options and Create
// use light discs shaped like the game's Back and Start discs (shared_31 and shared_33), with pictograms
// from Kenney's PlayStation 5 Input Prompts. The debug cvar prompts_ps_map can still
// point a slot at a dictionary bitmap, to try one without a build.
inline constexpr std::string_view kUnrelatedBitmaps[] = {"shared_5.dds", "shared_8.dds", "shared_28.dds", "shared_32.dds", "shared_34.dds", "shared_54.dds", "shared_55.dds"};
struct PsSource {
  Slot slot;
  const char* bitmap;
  const char* file;
};

inline constexpr PsSource kPsSources[kSlotCount] = {
    {Slot::A, "shared_24.dds", "ps_cross"},   {Slot::B, "shared_13.dds", "ps_circle"},  {Slot::X, "shared_15.dds", "ps_square"},
    {Slot::Y, "shared_36.dds", "ps_triangle"}, {Slot::LB, nullptr, "ps_l1"},            {Slot::RB, nullptr, "ps_r1"},
    {Slot::LT, nullptr, "ps_l2"},              {Slot::RT, nullptr, "ps_r2"},            {Slot::Start, nullptr, "ps_options"},
    {Slot::Back, nullptr, "ps_share"},         {Slot::Phone, nullptr, "ps_share"},
    {Slot::Dpad, nullptr, ""},                 {Slot::Stick, nullptr, ""},
    {Slot::StickCap, nullptr, ""},
};

// "LB=shared_8.dds, RB=shared_32.dds" -> [(LB, "shared_8.dds"), ...]; unknown slots and empty names are skipped.
inline std::vector<std::pair<Slot, std::string>> ParsePsMap(std::string_view text) {
  std::vector<std::pair<Slot, std::string>> out;
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t comma = text.find(',', pos);
    if (comma == std::string_view::npos) comma = text.size();
    std::string_view item = text.substr(pos, comma - pos);
    pos = comma + 1;
    while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.remove_prefix(1);
    while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.remove_suffix(1);
    const size_t eq = item.find('=');
    if (eq == std::string_view::npos) continue;
    std::string_view slot_name = item.substr(0, eq);
    std::string_view bitmap = item.substr(eq + 1);
    while (!slot_name.empty() && slot_name.back() == ' ') slot_name.remove_suffix(1);
    while (!bitmap.empty() && bitmap.front() == ' ') bitmap.remove_prefix(1);
    Slot slot = Slot::A;
    if (bitmap.empty() || !SlotFromName(slot_name, &slot)) continue;
    out.emplace_back(slot, std::string(bitmap));
  }
  return out;
}

// What the PlayStation family shows in `slot`: the game's bitmap (the override of prompts_ps_map first, then the table) when `has_bitmap(name)` says the dictionary holds it, else
// the shipped file when `has_file(stem)` says it is there, else nothing (the original art stays).
template <class HasBitmap, class HasFile>
Art PlayStationArt(Slot slot, const std::vector<std::pair<Slot, std::string>>& overrides, HasBitmap&& has_bitmap, HasFile&& has_file) {
  for (const auto& o : overrides)
    if (o.first == slot && has_bitmap(o.second)) return {ArtKind::GameBitmap, o.second};
  const PsSource& src = kPsSources[size_t(slot)];
  if (src.bitmap && *src.bitmap && has_bitmap(std::string(src.bitmap))) return {ArtKind::GameBitmap, src.bitmap};
  if (src.file && *src.file) {
    const std::string file(src.file);
    if (has_file(file)) return {ArtKind::File, file};
  }
  return {};
}

// Where the keys go in the stick picture (128x64). The movie writes the stick's name in black across its middle, so the
// caps sit in the two strips beside it: four as two columns of two ("W A" over "S D"), two as one on each side, a single
// one on the right.
struct CapBox {
  int x, y, w, h;
};
inline std::vector<CapBox> StickCapBoxes(size_t count, int width, int height) {
  const int w = width / 4, h = height / 2, right = width - w, middle = height / 4;
  if (count == 4) return {{0, 0, w, h}, {right, 0, w, h}, {0, h, w, h}, {right, h, w, h}};
  if (count == 2) return {{0, middle, w, h}, {right, middle, w, h}};
  if (count == 1) return {{right, middle, w, h}};
  return {};
}

// The stick's picture: each cap in its box, dark with a light letter, so the movie's black "LS" does not show over it. Empty when `caps` cannot be placed.
inline Bitmap ComposeStickCaps(const std::vector<Bitmap>& caps, int width, int height) {
  const std::vector<CapBox> boxes = StickCapBoxes(caps.size(), width, height);
  if (boxes.empty() || width < 4 || height < 2) return {};
  Bitmap out = MakeBitmap(uint32_t(width), uint32_t(height));
  for (size_t i = 0; i < caps.size(); ++i) Over(out, Resample(caps[i], uint32_t(boxes[i].w), uint32_t(boxes[i].h)), boxes[i].x, boxes[i].y);
  for (size_t p = 0; p + 3 < out.rgba.size(); p += 4)
    for (int c = 0; c < 3; ++c) out.rgba[p + c] = static_cast<uint8_t>(255 - out.rgba[p + c]);
  return out;
}

// The stick seen from the side carries keys: each binding gives its last key ("Up,W" gives W), so a rebound key shows. The movie
// writes the stick's name across the picture, so the painter draws the caps dark.
inline Art StickKeysArt(std::initializer_list<const std::string*> lists) {
  std::string id = "stick_keys:";
  bool first = true;
  for (const std::string* list : lists) {
    const std::string key = list->substr(list->find_last_of(',') + 1);
    if (key.empty()) return {};
    id += first ? key : "," + key;
    first = false;
  }
  return {ArtKind::File, id};
}
// The vinyl editor's and the map's: the keys a player tries first, W A over S D.
inline Art VinylStickCapArt(const std::string& up, const std::string& left, const std::string& down, const std::string& right) {
  return StickKeysArt({&up, &left, &down, &right});
}
// The shape list changes the shape left and right.
inline Art VinylStickSidesArt(const std::string& left, const std::string& right) { return StickKeysArt({&left, &right}); }
// The layer list marks a layer with a press of the stick.
inline Art VinylStickPressArt(const std::string& press) { return StickKeysArt({&press}); }

// The replay viewer reads Accept (pause and resume), Back (frame advance) and Start (menu) at once, with no menu up, so a
// key two of them share would do both. There Start keeps all its keys, Enter and Esc, and Accept and Back give theirs up:
// Space pauses, Backspace advances. A list without the keys of another, or the whole list when nothing would be left.
inline std::string KeysWithout(std::string_view list, std::string_view taken) {
  auto next = [](std::string_view& rest) {
    const size_t comma = rest.find(',');
    std::string_view item = rest.substr(0, comma);
    rest.remove_prefix(comma == std::string_view::npos ? rest.size() : comma + 1);
    while (!item.empty() && item.front() == ' ') item.remove_prefix(1);
    while (!item.empty() && item.back() == ' ') item.remove_suffix(1);
    return item;
  };
  auto same = [](std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
  };
  std::string out;
  for (std::string_view rest = list; !rest.empty();) {
    const std::string_view key = next(rest);
    bool used = key.empty();
    for (std::string_view other = taken; !used && !other.empty();) used = same(key, next(other));
    if (!used) out += (out.empty() ? "" : ",") + std::string(key);
  }
  return out.empty() ? std::string(list) : out;
}
inline std::string ReplayAcceptKeys(std::string_view accept, std::string_view start) { return KeysWithout(accept, start); }
inline std::string ReplayBackKeys(std::string_view back, std::string_view start) { return KeysWithout(back, start); }
// The key in the MENU picture: Esc rather than Enter, as it opens the menu everywhere else.
inline std::string ReplayMenuKeys(std::string_view start, std::string_view accept) { return KeysWithout(start, accept); }

// What `family` shows in `slot` in `ctx`. `key_of(cvar)` = the key a binding cvar gives ("" = none).
template <class HasBitmap, class HasFile, class KeyOf>
Art Decide(Family family, Context ctx, Slot slot, const std::vector<std::pair<Slot, std::string>>& overrides, HasBitmap&& has_bitmap, HasFile&& has_file, KeyOf&& key_of) {
  switch (family) {
    case Family::Xbox: return {};
    case Family::PlayStation: return PlayStationArt(slot, overrides, has_bitmap, has_file);
    case Family::Keyboard: {
      if (slot == Slot::Dpad || slot == Slot::Stick || slot == Slot::StickCap) {
        // The vinyl editor: its d-pad pictures raise and lower the camera, which the wheel does, and its
        // stick is the direction keys. Elsewhere only the map's d-pad pictures carry keys.
        if ((ctx == Context::VinylEdit || ctx == Context::VinylShapes) && slot != Slot::StickCap)
          return has_file(std::string("mouse_wheel")) ? Art{ArtKind::File, "mouse_wheel"} : Art{};
        // The side view of a stick: the vinyl editor's pages, and the one beside PAN on the map. The painter fills in its
        // keys (VinylStickCapArt, VinylStickSidesArt, VinylStickPressArt).
        if (slot == Slot::StickCap) {
          // The replay viewer's SLOW reads the stick.
          if (ctx == Context::Replay) return Art{ArtKind::File, "stick_sides"};
          if (ctx == Context::VinylShapes) return Art{ArtKind::File, "stick_sides"};
          if (ctx == Context::VinylLayers) return Art{ArtKind::File, "stick_press"};
          return ctx == Context::VinylEdit || ctx == Context::Map ? Art{ArtKind::File, "stick_keys"} : Art{};
        }
        // The photo album's SELECT PHOTO and NEXT/PREV PHOTO draw the round pad (shared_50, the Stick slot), as the map's CHANGE
        // TARGET does. Photo mode shares the movie; its own stick pictures are the ones with letters (StickCap) and stay.
        if (ctx != Context::Map && ctx != Context::Album) return {};
        const std::string_view cvars[] = {"kb_ui_up", "kb_ui_down", "kb_ui_left", "kb_ui_right"};
        std::string id = "arrow_keys";
        for (size_t i = 0; i < 4; ++i) {
          const std::string key = key_of(cvars[i]);
          if (key.empty()) return {};
          id += i == 0 ? ":" : ",";
          id += key;
        }
        return {ArtKind::File, id};
      }
      // The pictures whose key differs on the replay page: the painter fills them in (ReplayAcceptKeys and the others).
      if (ctx == Context::Replay && slot == Slot::A) return Art{ArtKind::KeyCap, "replay_accept"};
      if (ctx == Context::Replay && slot == Slot::Start) return Art{ArtKind::KeyCap, "replay_start"};
      if (ctx == Context::Replay && slot == Slot::B) return Art{ArtKind::KeyCap, "replay_back"};
      for (std::string_view cvar : KeyCvars(slot, ctx)) {
        if (cvar.empty()) continue;
        const std::string key = key_of(cvar);
        if (!key.empty()) return {ArtKind::KeyCap, key};
      }
      return {};
    }
  }
  return {};
}

// ---- the game's own bitmaps, read back ---------------------------------------------------------------------------------------------------
//
// The dictionary's glyphs are DXT5 (BC3), fmt 20, endian 8-in-16: every 16 bytes of a block are byte-swapped in pairs in the guest's memory, and the blocks of a small texture are
// tiled. keyboard_native.cpp reads the blocks of a texture out at their tiled offsets, in linear block order (row by row), so what arrives here is `blocks`: w/4 * h/4 blocks of
// 16 bytes, still swapped. (The painter writes in the other direction with modloader's CompressBlocks + TileXbox360, which ends in the same swap.)

// One block -> 16 RGBA pixels, row by row. Colour is always the four-colour mode (BC2 / BC3 never use the 3-colour + transparent one).
inline void DecodeBc3GuestBlock(const uint8_t* guest, uint8_t out_rgba[64]) {
  uint8_t b[16];
  for (int i = 0; i < 8; ++i) {
    b[2 * i] = guest[2 * i + 1];
    b[2 * i + 1] = guest[2 * i];
  }
  // alpha: two endpoints and 16 three-bit indices
  const int a0 = b[0], a1 = b[1];
  int pal[8];
  pal[0] = a0;
  pal[1] = a1;
  if (a0 > a1) {
    for (int k = 1; k <= 6; ++k) pal[1 + k] = ((7 - k) * a0 + k * a1) / 7;
  } else {
    for (int k = 1; k <= 4; ++k) pal[1 + k] = ((5 - k) * a0 + k * a1) / 5;
    pal[6] = 0;
    pal[7] = 255;
  }
  uint64_t abits = 0;
  for (int i = 0; i < 6; ++i) abits |= uint64_t(b[2 + i]) << (8 * i);
  // colour: two RGB565 endpoints and 16 two-bit indices
  const uint16_t c0 = uint16_t(b[8] | (b[9] << 8)), c1 = uint16_t(b[10] | (b[11] << 8));
  auto expand = [](uint16_t v, int rgb[3]) {
    const int r = (v >> 11) & 31, g = (v >> 5) & 63, bl = v & 31;
    rgb[0] = (r << 3) | (r >> 2);
    rgb[1] = (g << 2) | (g >> 4);
    rgb[2] = (bl << 3) | (bl >> 2);
  };
  int col[4][3];
  expand(c0, col[0]);
  expand(c1, col[1]);
  for (int c = 0; c < 3; ++c) {
    col[2][c] = (2 * col[0][c] + col[1][c]) / 3;
    col[3][c] = (col[0][c] + 2 * col[1][c]) / 3;
  }
  const uint32_t cbits = uint32_t(b[12]) | (uint32_t(b[13]) << 8) | (uint32_t(b[14]) << 16) | (uint32_t(b[15]) << 24);
  for (int i = 0; i < 16; ++i) {
    const int ci = int((cbits >> (2 * i)) & 3);
    out_rgba[i * 4 + 0] = uint8_t(col[ci][0]);
    out_rgba[i * 4 + 1] = uint8_t(col[ci][1]);
    out_rgba[i * 4 + 2] = uint8_t(col[ci][2]);
    out_rgba[i * 4 + 3] = uint8_t(pal[(abits >> (3 * i)) & 7]);
  }
}

// `blocks` (w/4 * h/4 blocks, linear, as read from the guest) -> w x h RGBA8, tightly packed; empty when the size or the byte count does not fit.
inline std::vector<uint8_t> DecodeBc3GuestSurface(const std::vector<uint8_t>& blocks, uint32_t w, uint32_t h) {
  if (w == 0 || h == 0 || (w % 4) || (h % 4)) return {};
  const uint32_t bw = w / 4, bh = h / 4;
  if (blocks.size() != size_t(bw) * bh * 16) return {};
  std::vector<uint8_t> rgba(size_t(w) * h * 4, 0);
  uint8_t px[64];
  for (uint32_t by = 0; by < bh; ++by) {
    for (uint32_t bx = 0; bx < bw; ++bx) {
      DecodeBc3GuestBlock(blocks.data() + (size_t(by) * bw + bx) * 16, px);
      for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 4; ++x)
          for (uint32_t c = 0; c < 4; ++c) rgba[(size_t(by * 4 + y) * w + (bx * 4 + x)) * 4 + c] = px[(y * 4 + x) * 4 + c];
    }
  }
  return rgba;
}

// The standard (unswapped) form of a block, for the test and for anything that wants to feed the decoder a block it built by hand.
inline void SwapGuestPairs(const uint8_t in[16], uint8_t out[16]) {
  for (int i = 0; i < 8; ++i) {
    out[2 * i] = in[2 * i + 1];
    out[2 * i + 1] = in[2 * i];
  }
}

}  // namespace larecomp::prompts

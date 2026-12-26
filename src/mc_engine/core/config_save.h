#pragma once
//
// Saving the settings the player changed into larecomp.toml.
//
// The SDK's rex::cvar::SaveConfig is not used for this: it writes a string as
// a quoted Windows path with bare backslashes, so a sequence such as \U starts an escape and the file fails to parse on
// the next launch; it truncates the file in place, so a crash mid-write loses it;
// it drops the lines of cvars this process never registered; and it saves every
// value that differs from its default, including the ones given on the command
// line for this run only.
//

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larecomp {
namespace cvar { enum class Source; }

struct CvarHold {
  std::string value;
  cvar::Source source{};
  std::optional<std::string> preset;
  std::optional<std::string> scene;

  using Layer = std::optional<std::string> CvarHold::*;
  bool Visible(Layer layer) const { return layer == &CvarHold::scene || !scene; }

  void Remove(Layer layer, std::optional<cvar::Source> promote = {}) {
    auto& held = this->*layer;
    if (held && promote) {
      value = *held;
      source = *promote;
    }
    held.reset();
  }
};

// A value a menu keeps for the next launch instead of applying it now: the cvar
// name and its value text. Written whatever the cvar's live value is.
using HeldCvars = std::vector<std::pair<std::string, std::string>>;

// The TOML text that reads back as `value` for the cvar `name`: a quoted,
// escaped string for a string cvar, the bare number or bool for the others.
// A cvar this build does not register (an SDK without it) is told by its value.
// Nullopt when no valid TOML can hold it (a string that is not UTF-8, a number
// that is not one): saving it would make the whole file unreadable.
std::optional<std::string> CvarTomlValue(std::string_view name, std::string_view value);

// LARecomp's own startup code sets cvars through SetFlagByName too (the texture
// cache sizes and the other GPU defaults it works out for this PC), so a save
// would take them for the player's choices and freeze them in the file: a later
// version with better defaults, or another graphics card, would no longer change
// them. Call this right after such a set. The cvar's value at that moment is
// remembered as its startup value, and a save does not write the cvar while it
// still has that value. Not for what the player picked (the save picker's
// user_name): that stays a change.
void NoteStartupCvar(std::string_view name);

// True when `name` was given a value with NoteStartupCvar and has it still: LARecomp's own default for
// this PC, not something anybody chose.
bool IsAtStartupValue(std::string_view name);

// A cvar the player chose even though its value is the default or the startup value: every later save writes its line.
void NoteKeptCvar(std::string_view name);
bool IsKeptCvar(std::string_view name);

// A cvar that belongs to this run only, such as a preview a menu row switches on while the row is
// highlighted: a save never writes its live value, whoever set it. A line the file already has for it
// is put back to the cvar's default (so an old save of the cvar is cleaned, not kept), and no line is
// ever added. Call it once at startup.
void NoteSessionOnlyCvar(std::string_view name);

// What a save does with one cvar, as the facts about it and a plain decision (so config_save_test.cpp can check every combination
// without a game). SaveCvarsToConfig builds the facts from the cvar system and acts on the answer.
struct CvarSaveFacts {
  bool is_command = false;            // a command, not a setting
  bool session_only = false;          // NoteSessionOnlyCvar
  bool changed_this_session = false;  // its source now is "set at run time" (SetFlagByName): a menu, the panel, the console, a scene
  bool debug_only = false;            // tagged .debug_only()
  bool held_by_scene = false;         // a scene holds it right now (SetCvarForScene)
  bool changed_before_scene = false;  // with held_by_scene: its source was "set at run time" when the scene took it
  bool kept = false;                  // NoteKeptCvar
};

enum class CvarSaveAction : uint8_t {
  kSkip,              // not written; a line the file has stays as it is
  kPutDefault,        // session only: a line the file has is put back to the default, none is added
  kWriteLive,         // the cvar's live value
  kWriteBeforeScene,  // the value the cvar had before the scene took it (the player's own change, not the scene's)
};

// The rule. A cvar a scene holds is judged by what it was before the scene took it: the scene's value is never written, a
// command-line, environment or file value stays out as it always did, and a value the player had changed earlier is written as
// the player left it.
inline CvarSaveAction DecideCvarSave(const CvarSaveFacts& f) {
  if (f.is_command) {
    return CvarSaveAction::kSkip;
  }
  if (f.session_only) {
    return CvarSaveAction::kPutDefault;
  }
  const bool changed = f.held_by_scene ? f.changed_before_scene : f.changed_this_session;
  if ((!changed && !f.kept) || f.debug_only) {
    return CvarSaveAction::kSkip;
  }
  return f.held_by_scene ? CvarSaveAction::kWriteBeforeScene : CvarSaveAction::kWriteLive;
}

// A scene (the trailer toolkit's `set` key) changes settings for its run and puts them back when it ends. It goes through these two
// instead of SetFlagByName, so that a save in the middle of the scene does not write the scene's values to larecomp.toml and the
// end of the scene puts back exactly what was there.
// SetCvarForScene: SetFlagByName, and the first time a cvar is taken, its value and where that value came from (default, file,
// environment, command line, run time) are remembered. False when the cvar does not take the value, as SetFlagByName.
// RestoreCvarForScene: the remembered value is set again (so the cvar's change callback runs) and the cvar's source goes back to
// what it was, so a value that came from the command line is not a change a later save would write. False when nothing was held, or
// the old value is not accepted any more.
// SaveCvarsToConfig leaves a held cvar's value out (DecideCvarSave).
bool SetCvarForScene(std::string_view name, std::string_view value);
bool RestoreCvarForScene(std::string_view name);
// Preset rows sit below scene holds and above the value saved in the player's config.
bool SetCvarForPreset(std::string_view name, std::string_view value);
cvar::Source CvarSourceUnderHolds(std::string_view name);
// With keep=true the preset's value becomes the player's runtime value.
bool RestoreCvarForPreset(std::string_view name, bool keep);

// Merges into the file what the player changed while the game ran (cvars whose
// last writer was SetFlagByName), plus `held`. Everything else in the file stays
// as it is: other lines, comments, keys of cvars this build does not have. Values
// from the command line or the environment are not written. A changed value that
// is back at its default, or at its startup value (NoteStartupCvar), only rewrites
// an existing line unless it overrides a legacy value, the first-start preset, or a
// row inherited from CUSTOM's origin. time_of_day is also written while time_of_day_hold
// is on, when this run gave it a value: that is the hour being held. Debug-only cvars leave their file lines alone,
// except for the CUSTOM origin, which is saved as preset bookkeeping. A cvar a scene
// holds (SetCvarForScene) counts as what it was
// before the scene took it: the scene's value is never written. `held` is the exception: a
// value a menu holds for the next launch is written whatever the cvar is. The file is replaced in one step (see
// profiles::EditConfig). False, with the file as it was, when it cannot be written.
// An excluded cvar is left exactly as it was in the file, even when held.
using CvarSaveExclusion = bool (*)(std::string_view name);
bool SaveCvarsToConfig(const std::filesystem::path& path, const HeldCvars& held = {},
                       CvarSaveExclusion exclude = nullptr);

// Only `held`, none of the live cvars.
bool SaveHeldCvarsToConfig(const std::filesystem::path& path, const HeldCvars& held);

}  // namespace larecomp

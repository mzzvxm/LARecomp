// larecomp - Save profiles on disk
//
// The pre-runtime view of the saves under the user data root: which gamertags
// have a save, the marker the SDK's content manager keeps, and the two lines of
// larecomp.toml the save picker is allowed to touch. Standard library only, so
// it can be exercised without the SDK.
//
// This file is yours to edit. 'rexglue migrate' will NOT overwrite it.

#pragma once

#include <iosfwd>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace larecomp::profiles {

namespace fs = std::filesystem;

// One save the player can pick: a directory under the user data root named after
// the gamertag, holding <title id>/00000001/<package>/<file>.
struct Profile {
  std::string name;                  // directory name == gamertag, UTF-8
  fs::file_time_type last_played{};  // newest file under the saved-game packages
  bool has_save = false;             // false: named by user_name, nothing written yet
};

// The SDK fork's UserProfile::SanitizeName: what a typed name becomes before it
// names a directory. A copy for builds whose SDK does not have it.
std::string SanitizeName(std::string_view raw);

// Directory names of the user data root that are not saves: the shared cache,
// achievements and Rate My Ride folders, the hex XUID / title id directories,
// anything hidden. A gamertag with one of these names would write into them.
bool IsReservedName(std::string_view name);

// Windows folders ignore case; ASCII is enough for the names that can collide.
bool SameName(std::string_view a, std::string_view b);

using Sanitizer = std::string (*)(std::string_view);

// A path for a log line, as UTF-8. Never throws: a name that is no valid UTF-16 gives a placeholder.
std::string DisplayPath(const fs::path& path);

// Drops a character cut in half at the end of a UTF-8 string (a name is cut to a number of bytes).
std::string WholeCharacters(std::string name);

// Every save under `root`, newest first. A directory counts when it holds a
// saved-game package and its name survives `sanitize` unchanged: user_name goes
// through the sanitizer before it names the directory, so any other name could
// never be reached by choosing it.
// Never throws for anything found on disk: what cannot be read is left out, and said in `problems`.
std::vector<Profile> Enumerate(const fs::path& root, Sanitizer sanitize,
                               std::vector<std::string>* problems = nullptr);

// <root>/.profile: the directory name the SDK's content manager last filed the
// profile under. When user_name differs from it and the directory it names
// exists, the content manager RENAMES that directory to the new name.
std::string ReadMarker(const fs::path& root);
bool WriteMarker(const fs::path& root, std::string_view name);

// A TOML basic string, escaped the way the SDK's own serializer does.
std::string QuoteTomlString(std::string_view value);

// One edit of the flat `key = value` larecomp.toml. `value` is the raw TOML text
// (already quoted for strings); nullopt removes the key.
struct ConfigEdit {
  std::string key;
  std::optional<std::string> value;
  // Only rewrite the line when the file already has one; never add it. For a
  // value that is back at its default: no line is needed, but a stale one must
  // not keep the old value.
  bool update_only = false;
  // Older spellings of the same setting. When the file holds one of them, the
  // key is added even with update_only: without its own line the older one
  // would decide the value again on the next start.
  std::vector<std::string> old_keys = {};
};

// Rewrites just these keys in place and leaves every other byte of the file
// alone, creating the file when it is missing. A new key is added above the
// first [table] (that is where the cvars live), except a dotted key whose table
// the file has: it goes into that table. A key inside a table is found by its
// full dotted name. A comment after a rewritten value stays. The file is written to a temporary one and moved over it, so a crash
// mid-write cannot leave half a config, and writers in this process take turns.
// The SDK's SaveConfig is no substitute: it serializes every cvar that differs
// from its default, whatever set it, and drops the lines of cvars this process
// never registered. SaveCvarsToConfig (mc_engine/core/config_save.h) builds the edits
// for a whole save from the cvar registry.
bool EditConfig(const fs::path& config, const std::vector<ConfigEdit>& edits);

// Writes and flushes `data`: false when not all of it got out. EditConfig replaces no file without it.
bool WriteWhole(std::ostream& out, std::string_view data);

// UTF-8 <-> path, independent of the ANSI code page.
fs::path PathFromUtf8(std::string_view utf8);
std::string Utf8FromPath(const fs::path& path);

// The picker's ALWAYS USE THIS SAVE box as it opens. A first start never ticks it by
// itself: a player would not know why the picker never came back.
inline bool RememberTickedAtStart(bool saved_choice, bool first_run) { return saved_choice && !first_run; }

// Whether the chosen name is written to the config: with the box ticked, and on a
// first start in any case, so that a game closed before its first save keeps the name.
inline bool KeepsChosenName(bool ticked, bool first_run) { return ticked || first_run; }

}  // namespace larecomp::profiles

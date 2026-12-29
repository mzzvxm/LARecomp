// Drop-in model replacement, modloader style.
//
//   <exe>/modloader/<any mod name>/<asset name>.obj
//   e.g. modloader/sonic/drv_mp_01_set.obj
//
// (mods/ and models/ work as well; see ModRootDir.)
//
// Wheels go in a "rims" folder inside the mod, since a wheel and a character are
// different assets under different archive paths:
//
//   <exe>/modloader/<any mod name>/rims/<wheel name>.glb
//   e.g. modloader/vw/rims/whl_am_volk_te37.glb
//
// In either folder a mesh named "all" stands in for every asset of that kind.
//
// At startup each .obj is baked into a drawable resource and packed into
// <game data>/xarchive_mods.rpf, which is appended to the archive list the
// engine mounts. Every archive mounts at the same point ("a:/archive/"), and
// fiDevice::GetDevice (sub_821CB488) walks that mount's device list from the
// last registered backwards, falling through when a device does not hold the
// file -- so the mod archive wins per file and everything it does not contain
// still comes from the shipped archives. Original game files are never touched.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <span>
#include <vector>
#include <system_error>

#include "mod_paths.h"

namespace mc::modloader {

// The mod folder beside the executable. Three names are accepted, the first
// one present wins: modloader/, mods/, models/. With none of them present it
// is modloader/, which is what anything creating the folder makes. The case of
// the name does not matter (mod_paths.h): "Mods" is found on Linux too.
inline std::filesystem::path ModRootDir(const std::filesystem::path& exe_dir) {
    std::error_code ec;
    constexpr const char* kNames[] = {"modloader", "mods", "models"};
    // Probe the names as written first so common folder names need no directory scan.
    for (const char* name : kNames) {
        const std::filesystem::path dir = exe_dir / name;
        if (std::filesystem::is_directory(dir, ec)) return dir;
    }
    // None is there as written: one look at the folder for the three names in any case.
    const std::vector<std::string> names = EntryNames(exe_dir, /*directories_only=*/true);
    for (const char* name : kNames) {
        const int pick = PickNoCase(names, name);
        if (pick >= 0) return exe_dir / std::filesystem::path(names[size_t(pick)]);
    }
    return exe_dir / "modloader";
}

// Folders in the mod folder that are not mods: the texture dumps
// (textures_dump/), loose replacements (textures_replace/), music and caches
// (any name starting with '.'). The case does not matter ("Music" is the music
// folder, not a mod called Music).
inline bool IsReservedModFolder(std::string_view name) {
    return name.empty() || name.front() == '.' || EqualsNoCase(name, "textures_dump") ||
           EqualsNoCase(name, "textures_replace") || EqualsNoCase(name, "music");
}

// Record mounted mod sources and keep their archives after downloaded content.
// Call after the initial mount and after sub_822C3EF0 mounts later content.
void PromoteModArchives(uint32_t manager);

// Scans the mod folder, builds xarchive_mods.rpf and prepares the archive list the
// engine will mount. Call once at startup, before guest code runs.
void Init();
const char* CheckTestDrive(std::string_view name, uint64_t capacity);

// The file on disk that went into the mod archive for `archive_path` (a raw file a mod ships as
// modloader/<mod>/files/<archive_path>, e.g. "ui/mc4stringtable.strtbl"; compared case-insensitively),
// or an empty path when none did: no mod ships it, the mod archive is not in use (the model_mods
// setting is off, there is no mod folder, the archive could not be built), or the file was skipped.
// With the same path in two mods the first one is the one in the archive, and so the one named here.
// Valid once Init() has run; before that it answers with an empty path.
std::filesystem::path ModRawFile(std::string_view archive_path);

// The mods whose file in the mod archive holds these bytes; empty when none does. Any thread, once Init() has run.
std::vector<std::string> ModsWithData(std::span<const uint8_t> bytes);

// Appends the mod archive to the ';'-separated list the engine just copied into
// its parse buffer. `buffer` is the guest address of that buffer and `capacity`
// its size in bytes, terminator included. Does nothing when the modloader is
// inactive, when the archive is already listed, or when it would not fit.
void AppendModArchiveTo(uint32_t buffer, size_t capacity);

// Writes into a car config that asks for its rim by name (byte 0x844 past the
// end of `catalog`) the rim's place in `catalog`. Returns it, or -1 with the
// config untouched.
int ResolveConfigRim(std::vector<uint8_t>& config, const std::vector<std::string>& catalog);

// Renames a new car's driver animation name, in place, to the one it borrows
// (its donor's unless parts.txt says `driver = <car>`). `buffer` is a guest
// string the engine just formatted: a pack path, a dictionary path or an
// animation name. Does nothing when no new car is named in it or the result
// would not fit in `capacity` bytes, terminator included.
void AliasDriverAnimName(uint32_t buffer, size_t capacity);

}  // namespace mc::modloader

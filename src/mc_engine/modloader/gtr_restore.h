// The Nissan GT-R (R35), made a car of the base game again.
//
// MCLA ships the model (vp_nsn_gtr_08), its wheel and its pictures, and leaves
// the car out: it is in no list, its tune is a placeholder and it has no car
// config, cameras, parts menu or engine sound. Everything missing is made here
// at startup from the player's own xarchive_cache.rpf, kept in memory and handed
// to the game when it asks. No game file is shipped; what is compiled in is what
// the restoration changes (gtr_restore_data.inc).
#pragma once

#include <filesystem>

namespace mc::modloader::gtr {

// The Nissan GT-R (R35), which the game ships unfinished, made from the game's
// own files and held in memory: no archive, nothing written to disk. The game is
// handed each file as it asks for it (the hooks in gtr_restore.cpp).
// `mod_archive` is this start's mod archive, empty when no mod built one; its
// copies are the ones built on. Call once, before guest code runs.
void Prepare(const std::filesystem::path& game_root, const std::filesystem::path& mod_archive);

}  // namespace mc::modloader::gtr

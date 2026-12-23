// The names a custom track gets in game.dat and sounds.dat, and how long they may be.
//
// An object's name is stored with a one byte length (audio_dat.h), so a name over 255 bytes
// writes a broken index and the game crashes while loading it. The longest name built from a
// track is its wave leaf, MUSIC_<bank>_<bank>_RIGHT, which carries the bank name twice.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace mc::music {

constexpr size_t kMaxObjectName = 255;
// "MUSIC_" + bank + "_" + bank + "_RIGHT" is twice the bank plus 13.
constexpr size_t kMaxBankName = (kMaxObjectName - 13) / 2;
// A radio entry's own name (GENRE_<tail>) goes into its cue as SND_<name>.
constexpr size_t kMaxSongName = kMaxObjectName - 4;

// `name` as it is when it fits. A longer one is cut and ends with a number made from the whole
// name, so two long names that start alike stay apart. A name that fits never changes: saved
// playlists refer to it.
inline std::string FitName(std::string_view name, size_t limit) {
    if (name.size() <= limit) return std::string(name);
    uint32_t hash = 2166136261u;  // FNV-1a
    for (unsigned char c : name) hash = (hash ^ c) * 16777619u;
    char tail[10];
    std::snprintf(tail, sizeof(tail), "_%08X", static_cast<unsigned>(hash));
    return std::string(name.substr(0, limit - 9)) + tail;
}

inline std::string LeafName(std::string_view bank_upper, const char* side_upper) {
    std::string out = "MUSIC_";
    out.append(bank_upper).append("_").append(bank_upper).append("_").append(side_upper);
    return out;
}

}  // namespace mc::music

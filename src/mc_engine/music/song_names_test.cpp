// Host test: the names built for a track with a very long file name still make a .dat that parses.
//   clang++ -std=c++20 -I src src/mc_engine/music/song_names_test.cpp src/mc_engine/music/audio_dat.cpp
#include <cstdio>
#include <string>
#include <vector>

#include "mc_engine/music/audio_dat.h"
#include "mc_engine/music/song_names.h"

using namespace mc::music;

static int g_failures = 0;
#define CHECK(x) \
    do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++g_failures; } } while (0)

// An empty container: version, no payload, no strings, no objects, no fixups.
static std::vector<uint8_t> Empty() {
    std::vector<uint8_t> out;
    for (uint32_t v : {0u, 0u, 4u, 0u, 0u, 0u, 0u, 0u})
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(v >> shift));
    return out;
}

// The names of one track, added to a container which is then read back.
static bool RoundTrips(const std::string& tail) {
    const std::string bank = FitName(tail, kMaxBankName);
    const std::string song = FitName("ELECTRONIC_" + tail, kMaxSongName);
    AudioDat dat;
    std::string error;
    if (!dat.Parse(Empty(), error)) return false;
    for (const std::string& name :
         {LeafName(bank, "LEFT"), LeafName(bank, "RIGHT"), "SND_" + song, song}) {
        if (name.size() > kMaxObjectName) return false;
        dat.AddObject(name, std::vector<uint8_t>(16, 0));
    }
    AudioDat again;
    return again.Parse(dat.Serialize(), error) && again.object_count() == 4;
}

int main() {
    for (size_t length : {1u, 100u, 121u, 122u, 133u, 255u, 600u}) CHECK(RoundTrips(std::string(length, 'A')));

    // A name that fits is the name as before.
    const std::string longest(kMaxBankName, 'B');
    CHECK(kMaxBankName == 121);
    CHECK(FitName(longest, kMaxBankName) == longest);
    CHECK(LeafName(longest, "RIGHT").size() == kMaxObjectName);

    // Cut names are inside the limit and names that differ only at the end stay apart.
    const std::string a = FitName(std::string(200, 'C') + "ONE", kMaxBankName);
    const std::string b = FitName(std::string(200, 'C') + "TWO", kMaxBankName);
    CHECK(a.size() == kMaxBankName && b.size() == kMaxBankName);
    CHECK(a != b);

    if (g_failures) return 1;
    std::printf("song names: all checks passed\n");
    return 0;
}

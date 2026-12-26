// Check of AudioDat::Merge, no game needed.
#include "mc_engine/music/audio_dat.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using mc::music::AudioDat;
using Bytes = std::vector<uint8_t>;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAILED: %s\n", what);
    }
}

uint32_t Load32(const Bytes& data, size_t at) {
    return (uint32_t{data[at]} << 24) | (uint32_t{data[at + 1]} << 16) |
           (uint32_t{data[at + 2]} << 8) | data[at + 3];
}

// An empty database: version 0x16, no payload, strings, objects or fixups.
AudioDat Empty() {
    const Bytes blob = {0, 0, 0, 0x16, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0,
                        0, 0, 0, 0,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    AudioDat dat;
    std::string error;
    Check(dat.Parse(blob, error), "an empty database reads");
    return dat;
}

// Type, room for the name offset, the flags at +5, and a body.
Bytes Rec(uint8_t type, const std::string& body, uint8_t flags = 0xAA) {
    Bytes record = {type, 0, 0, 0, 0, 0, 0, 2, flags};
    record.insert(record.end(), body.begin(), body.end());
    return record;
}

// The record without its name offset, which is each file's own.
bool Is(const AudioDat& dat, const char* name, const Bytes& want) {
    const Bytes got = dat.Record(name);
    return got.size() == want.size() && got[0] == want[0] &&
           std::memcmp(got.data() + 5, want.data() + 5, want.size() - 5) == 0;
}

// What the loader reads of a file: every record's name offset is where its name
// is in the name blob, and every fixup names a dword of the payload.
bool Whole(const AudioDat& dat, std::string& why) {
    const Bytes blob = dat.Serialize();
    AudioDat again;
    if (!again.Parse(blob, why)) return false;
    if (again.Serialize() != blob) {
        why = "does not round-trip";
        return false;
    }
    const uint32_t payload = Load32(blob, 4);
    size_t at = 8 + size_t{payload};
    at += 4 + Load32(blob, at);
    const uint32_t count = Load32(blob, at), names = Load32(blob, at + 4);
    at += 8;
    uint32_t name_at = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t length = blob[at];
        const uint32_t offset = Load32(blob, at + 1 + length);
        const uint32_t size = Load32(blob, at + 5 + length);
        if (size_t{offset} + size > payload || Load32(blob, 8 + size_t{offset} + 1) != name_at) {
            why = "record " + std::to_string(i) + " is misplaced";
            return false;
        }
        name_at += static_cast<uint32_t>(length) + 1;
        at += 9 + length;
    }
    if (name_at != names) {
        why = "wrong name blob size";
        return false;
    }
    for (int list = 0; list < 2; ++list) {
        const uint32_t fixups = Load32(blob, at);
        at += 4;
        for (uint32_t i = 0; i < fixups; ++i, at += 4) {
            const uint32_t value = Load32(blob, at);
            if (value < 8 || size_t{value} - 8 + 4 > payload) {
                why = "a fixup is outside the payload";
                return false;
            }
        }
    }
    return true;
}

// The dwords a fixup list names, in order: list 0 is A, 1 is B.
std::vector<uint32_t> Fixed(const AudioDat& dat, int list) {
    const Bytes blob = dat.Serialize();
    size_t at = 8 + size_t{Load32(blob, 4)};
    at += 4 + Load32(blob, at);
    const uint32_t count = Load32(blob, at);
    at += 8;
    for (uint32_t i = 0; i < count; ++i) at += 9 + size_t{blob[at]};
    for (int skip = 0; skip < list; ++skip) at += 4 + 4 * size_t{Load32(blob, at)};
    std::vector<uint32_t> out;
    const uint32_t fixups = Load32(blob, at);
    for (uint32_t i = 0; i < fixups; ++i)
        out.push_back(Load32(blob, 8 + size_t{Load32(blob, at + 4 + 4 * size_t{i})} - 8));
    return out;
}

}  // namespace

int main() {
    std::string why;

    AudioDat stock = Empty();
    stock.AddObject("MANAGER", Rec(1, "two songs"));
    stock.AddObject("VP_CAR_DEFAULT", Rec(2, "engine"));
    stock.AddObject("HORN", Rec(3, "horn"));

    {
        // A mod with songs and a mod with a car: neither loses anything.
        AudioDat songs = stock, car = stock;
        songs.ReplaceObject("MANAGER", Rec(1, "two songs and a third"));
        songs.AddObject("SONG_C", Rec(4, "c"));
        car.AddObject("VP_NEW_DEFAULT", Rec(2, "other engine", 4));
        car.AddObject("VP_NEW_PROFILE", Rec(5, "profile"));

        for (const bool songs_first : {true, false}) {
            AudioDat both = songs_first ? songs : car;
            const auto result = both.Merge(&stock, songs_first ? car : songs);
            Check(result.added == (songs_first ? 2u : 1u) &&
                      result.replaced == (songs_first ? 0u : 1u) && result.kept.empty(),
                  "songs and car: counts");
            Check(Is(both, "MANAGER", Rec(1, "two songs and a third")), "songs and car: song list");
            Check(Is(both, "SONG_C", Rec(4, "c")), "songs and car: song");
            Check(Is(both, "VP_NEW_DEFAULT", Rec(2, "other engine", 4)),
                  "songs and car: engine, its flags too");
            Check(Is(both, "VP_NEW_PROFILE", Rec(5, "profile")), "songs and car: profile");
            Check(Is(both, "HORN", Rec(3, "horn")), "songs and car: untouched record");
            Check(both.object_count() == 6, "songs and car: nothing twice");
            Check(Whole(both, why), "songs and car: whole");
        }

        // The same mod again brings nothing.
        AudioDat both = songs;
        both.Merge(&stock, car);
        const Bytes before = both.Serialize();
        const auto again = both.Merge(&stock, car);
        Check(again.added == 0 && again.replaced == 0 && again.kept.empty() &&
                  both.Serialize() == before, "the same mod twice changes nothing");
    }

    {
        // Two mods that change one record: the first one's stays, and is told.
        AudioDat first = stock, second = stock;
        first.ReplaceObject("HORN", Rec(3, "loud"));
        second.ReplaceObject("HORN", Rec(3, "louder"));
        second.ReplaceObject("VP_CAR_DEFAULT", Rec(2, "tuned"));
        const auto result = first.Merge(&stock, second);
        Check(result.kept == std::vector<std::string>{"HORN"}, "clash: named");
        Check(Is(first, "HORN", Rec(3, "loud")), "clash: the first mod's stays");
        Check(result.replaced == 1 && Is(first, "VP_CAR_DEFAULT", Rec(2, "tuned")),
              "clash: the rest still comes in");

        // The flags are part of the record.
        AudioDat plain = stock, flagged = stock;
        flagged.ReplaceObject("HORN", Rec(3, "horn", 4));
        Check(plain.Merge(&stock, flagged).replaced == 1 && Is(plain, "HORN", Rec(3, "horn", 4)),
              "a change of the flags alone comes in");

        // Without the shipped file a change cannot be told from the original.
        AudioDat blind = stock;
        const auto unknown = blind.Merge(nullptr, second);
        Check(unknown.replaced == 0 && unknown.kept.size() == 2 && Is(blind, "HORN", Rec(3, "horn")),
              "no shipped file: only new records");
    }

    {
        // Two mods that add one name, spelled each its own way.
        AudioDat first = stock, second = stock;
        first.AddObject("VP_NEW", Rec(2, "a"));
        second.AddObject("vp_new", Rec(2, "b"));
        const auto result = first.Merge(&stock, second);
        Check(result.added == 0 && result.kept.size() == 1 && first.object_count() == 4 &&
                  Is(first, "VP_NEW", Rec(2, "a")), "a name differing by case is the same name");
    }

    {
        // sounds.dat: a record's fixups and the strings they need come along.
        const auto leaf = [](AudioDat& dat, const char* name, char mark, const char* bank) {
            dat.AddString(bank);
            const uint32_t at = dat.AddObject(name, Rec(12, std::string(4, mark) + "BBBB"));
            dat.AddFixupA(at + 9);
            dat.AddFixupB(at + 13);
        };
        AudioDat base = Empty();
        leaf(base, "OLD", 'o', "MUSIC\\OLD");
        AudioDat first = base, second = base;
        leaf(first, "FIRST", 'f', "MUSIC\\FIRST");
        second.AddObject("PLAIN", Rec(6, "no fixups at all"));
        leaf(second, "SECOND", 's', "MUSIC\\SECOND");
        const uint32_t moved = second.ReplaceObject("OLD", Rec(12, "nnnnBBBB"));
        second.AddFixupA(moved + 9);
        second.AddFixupB(moved + 13);

        const auto result = first.Merge(&base, second);
        Check(result.added == 2 && result.replaced == 1, "fixups: counts");
        const std::vector<uint32_t> a = Fixed(first, 0), b = Fixed(first, 1);
        Check(a == std::vector<uint32_t>{0x6F6F6F6F, 0x66666666, 0x6E6E6E6E, 0x73737373},
              "fixups: A points at each record's own dword");
        Check(b == std::vector<uint32_t>(4, 0x42424242), "fixups: B too");
        const Bytes blob = first.Serialize();
        const std::string text(blob.begin(), blob.end());
        Check(text.find("MUSIC\\SECOND") != std::string::npos, "fixups: the string came along");
        Check(text.find("MUSIC\\OLD") == text.rfind("MUSIC\\OLD"), "fixups: no string twice");
        Check(Whole(first, why), "fixups: whole");
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

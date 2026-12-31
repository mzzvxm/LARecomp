// Host test for how the mod archive stores files with the same bytes (rpf3.h): once, so that a large set of mods
// stays under the 2 GiB an entry's offset can reach.
#include "archive_key_test.h"
#include "rpf3.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

std::vector<uint8_t> Bytes(size_t size, uint8_t seed) {
    std::vector<uint8_t> out(size);
    for (size_t i = 0; i < size; ++i) out[i] = static_cast<uint8_t>(seed + i * 7);
    return out;
}

}  // namespace

int main() {
    using namespace mc::modloader;
    UseTestArchiveKey();
    const auto path = std::filesystem::temp_directory_path() / "larecomp_rpf3_share_test.rpf";

    auto middle = Bytes(20000, 1);
    middle[10000] ^= 1;  // the same size and both ends as the first, another middle
    Rpf3Writer writer;
    writer.Add("cars/a/body_lod_0.xrsc", Bytes(20000, 1), 0xC0000001u, 1);
    writer.Add("cars/a/body_lod_1.xrsc", Bytes(20000, 1), 0xC0000001u, 1);
    writer.Add("cars/b/body_lod_0.xrsc", middle, 0xC0000001u, 1);
    writer.Add("tune/one.txt", Bytes(100, 3), 100, 0);
    writer.Add("tune/two.txt", Bytes(100, 3), 100, 0);
    writer.Add("tune/other.txt", Bytes(100, 4), 100, 0);
    Check(writer.Write(path), "written");

    Rpf3Reader reader;
    Check(reader.Open(path), "read back");
    const auto entry = [&reader](const char* name) {
        Rpf3Entry out;
        Check(reader.Find(name, out), name);
        return out;
    };
    const auto first = entry("cars/a/body_lod_0.xrsc"), second = entry("cars/a/body_lod_1.xrsc"),
               other = entry("cars/b/body_lod_0.xrsc");
    Check(first.data_offset() == second.data_offset(), "the same bytes are stored once");
    Check(first.data_offset() != other.data_offset(), "files that differ in the middle are not");
    Check(entry("tune/one.txt").data_offset() == entry("tune/two.txt").data_offset(), "plain files too");
    Check(entry("tune/one.txt").data_offset() != entry("tune/other.txt").data_offset(), "but not different ones");

    const struct {
        const char* name;
        std::vector<uint8_t> bytes;
    } wanted[] = {{"cars/a/body_lod_0.xrsc", Bytes(20000, 1)}, {"cars/a/body_lod_1.xrsc", Bytes(20000, 1)},
                  {"cars/b/body_lod_0.xrsc", middle},          {"tune/one.txt", Bytes(100, 3)},
                  {"tune/two.txt", Bytes(100, 3)},             {"tune/other.txt", Bytes(100, 4)}};
    for (const auto& want : wanted) {
        std::vector<uint8_t> got;
        Check(reader.ReadFile(entry(want.name), got) && got == want.bytes, want.name);
    }
    // Header, table and four payloads: 20000 twice over in 2048 byte sectors, and two small ones.
    Check(std::filesystem::file_size(path) <= 2048 * (2 + 10 + 10 + 1 + 1), "and the file is that much smaller");
    std::filesystem::remove(path);

    // Nothing may reach past 2 GiB: the top bit of an entry's offset marks a folder. Refused before a byte is
    // written, so the sources need not exist.
    Rpf3Writer large;
    large.AddFromFile("one.bin", "not-there", 1ull << 31, 0, 0);
    large.AddFromFile("two.bin", "not-there", 1ull << 31, 0, 0);
    Check(!large.Write(path), "an archive with an entry past 2 GiB is refused");
    Check(!std::filesystem::exists(path), "and none is left behind");
    Rpf3Writer crossing;  // both start below 2 GiB, the second ends past it
    crossing.AddFromFile("one.bin", "not-there", 1200ull << 20, 0, 0);
    crossing.AddFromFile("two.bin", "not-there", 1200ull << 20, 0, 0);
    Check(!crossing.Write(path), "an entry that ends past 2 GiB is refused");
    Check(!std::filesystem::exists(path), "and none is left behind either");

    if (g_failures) return 1;
    std::printf("rpf3_share: all passed\n");
    return 0;
}

// A damaged stream is noticed, and the file and the mod behind it are found (damaged_file_core.h, mod_source.h). No game: the stream is
// built here from LZX uncompressed blocks, and the archive by the mod loader's writer.
//   larecomp_damaged_file_test            exit 0 = passed
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "archive_key_test.h"
#include "damaged_file_core.h"
#include "lzx_stream.h"
#include "mod_source.h"

namespace {

int g_failures = 0;
#define CHECK(x) \
    do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++g_failures; } } while (0)

using larecomp::damaged::StreamStall;

constexpr int kFrames = 6;
constexpr uint32_t kFrame = lzx_native::kFrameSize;

void Word(std::vector<uint8_t>& out, uint32_t w) {
    out.push_back(static_cast<uint8_t>(w));
    out.push_back(static_cast<uint8_t>(w >> 8));
}

// One uncompressed block to a frame, each frame behind its two length bytes.
std::vector<uint8_t> MakeStream(std::vector<uint8_t>& plain, std::vector<size_t>& chunk_at) {
    std::vector<uint8_t> stream;
    for (int f = 0; f < kFrames; ++f) {
        std::vector<uint8_t> frame;
        // The first frame starts with the "no E8 translation" bit, then the block type (3) and its length in 24 bits.
        const uint32_t head = f == 0 ? (3u << 28) | (kFrame << 4) : (3u << 29) | (kFrame << 5);
        Word(frame, head >> 16);
        Word(frame, head & 0xFFFF);
        for (int r = 0; r < 3; ++r) {
            frame.insert(frame.end(), {1, 0, 0, 0});
        }
        for (uint32_t i = 0; i < kFrame; ++i) {
            const uint8_t byte = static_cast<uint8_t>((i * 7 + f * 13 + (i >> 8)) & 0xFF);
            frame.push_back(byte);
            plain.push_back(byte);
        }
        chunk_at.push_back(stream.size());
        stream.push_back(static_cast<uint8_t>(frame.size() >> 8));
        stream.push_back(static_cast<uint8_t>(frame.size()));
        stream.insert(stream.end(), frame.begin(), frame.end());
    }
    return stream;
}

struct Run {
    bool stalled = false;
    bool full = false;
    bool failed = false;
    std::vector<uint8_t> out, sample;
};

// As the streamer drives it: 32 KiB of input at a time until the output buffer is full, and no other way out.
Run Stream(const std::vector<uint8_t>& stream) {
    Run run;
    run.out.assign(kFrames * kFrame, 0);
    lzx_native::Chunks chunks;
    StreamStall stall;
    size_t read = 0, have = 0, at = 0;
    uint32_t done = 0;
    std::vector<uint8_t> buffer;
    for (int calls = 0; calls < 100000 && done < run.out.size(); ++calls) {
        if (at == have) {
            have = std::min<size_t>(stream.size() - read, 32768);
            buffer.assign(stream.begin() + static_cast<std::ptrdiff_t>(read), stream.begin() + static_cast<std::ptrdiff_t>(read + have));
            read += have;
            at = 0;
        }
        const uint32_t room = static_cast<uint32_t>(run.out.size()) - done;
        uint32_t written = 0, consumed = 0;
        stall.Input(1, buffer.data() + at, have - at);
        chunks.Step(buffer.data() + at, static_cast<uint32_t>(have - at), run.out.data() + done, room, written, consumed);
        done += written;
        at += consumed;
        if (stall.Note(1, room, written, consumed)) {
            run.stalled = true;
            break;
        }
    }
    run.full = done == run.out.size();
    run.failed = chunks.failed();
    run.sample = stall.sample();
    return run;
}

void TestStreams() {
    std::vector<uint8_t> plain;
    std::vector<size_t> chunk_at;
    const std::vector<uint8_t> good = MakeStream(plain, chunk_at);
    const Run ok = Stream(good);
    CHECK(ok.full && !ok.stalled && !ok.failed && ok.out == plain);

    std::vector<uint8_t> bad = good;
    bad[chunk_at[2] + 3] = 0;  // the block type of the third frame
    const Run damaged = Stream(bad);
    CHECK(damaged.failed && damaged.stalled && !damaged.full);
    CHECK(damaged.sample.size() == StreamStall::kSample);

    std::vector<uint8_t> cut(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(chunk_at[4] + 100));
    const Run truncated = Stream(cut);
    CHECK(!truncated.failed && truncated.stalled && !truncated.full);
}

void TestStall() {
    StreamStall stall;
    for (int i = 0; i < StreamStall::kLimit - 1; ++i) CHECK(!stall.Note(5, 100, 0, 0));
    CHECK(stall.Note(5, 100, 0, 0));
    CHECK(!stall.Note(5, 100, 0, 1));  // it moved: counting starts over
    CHECK(!stall.Note(5, 100, 0, 0));
    for (int i = 0; i < 2 * StreamStall::kLimit; ++i) CHECK(!stall.Note(6, 0, 0, 0));  // no room asks for nothing
    for (int i = 0; i < 2 * StreamStall::kLimit; ++i) CHECK(!stall.Note(i & 1 ? 7u : 8u, 100, 0, 0));  // one stream, not many
}

void TestFiles(const std::filesystem::path& dir) {
    std::vector<uint8_t> bytes((4u << 20) + 5000);
    uint32_t x = 2463534242u;  // xorshift, so that no stretch of the file repeats
    for (auto& byte : bytes) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        byte = static_cast<uint8_t>(x >> 24);
    }
    const size_t across = (4u << 20) - 20;  // over the edge of the block the search reads
    std::ofstream(dir / "plain.bin", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    const std::vector<uint8_t> sample(bytes.begin() + across, bytes.begin() + across + StreamStall::kSample);
    const auto at = larecomp::damaged::FindInFile(dir / "plain.bin", sample);
    CHECK(at && *at == across);
    CHECK(!larecomp::damaged::FindInFile(dir / "plain.bin", std::vector<uint8_t>(64, 0xAB)));
    CHECK(!larecomp::damaged::FindInFile(dir / "not-there.bin", sample));

    using namespace mc::modloader;
    std::vector<uint8_t> ours(5000), theirs(3000);
    for (size_t i = 0; i < ours.size(); ++i) ours[i] = static_cast<uint8_t>((i * 37) ^ (i >> 3) ^ 0x5A);
    for (size_t i = 0; i < theirs.size(); ++i) theirs[i] = static_cast<uint8_t>((i * 11) ^ (i >> 2) ^ 0xC3);
    Rpf3Writer writer;
    writer.SetOrigin("mod:Fast Wheels");
    CHECK(writer.Add("resources/a/one.xrsc", ours, 0x80000000u, 1));
    writer.SetOrigin("base:xarchive_cache.rpf");  // not a mod's: nothing to name
    CHECK(writer.Add("resources/A/two.xrsc", theirs, 0x80000000u, 1));
    CHECK(writer.Write(dir / "mods.rpf"));
    Rpf3Reader reader;
    CHECK(reader.Open(dir / "mods.rpf"));
    // Two mods can spell a shared directory differently. Both files must be reachable.
    Rpf3Entry entry{};
    CHECK(reader.Find("resources/a/one.xrsc", entry));
    CHECK(reader.Find("resources/a/two.xrsc", entry));
    const auto mine = larecomp::damaged::FindInFile(dir / "mods.rpf", std::span(ours).subspan(200, 64));
    const auto other = larecomp::damaged::FindInFile(dir / "mods.rpf", std::span(theirs).subspan(200, 64));
    CHECK(mine && other);
    CHECK(mine && ModsAtOffset(reader, writer.Sources(), *mine) == std::vector<std::string>{"Fast Wheels"});
    CHECK(other && ModsAtOffset(reader, writer.Sources(), *other).empty());

    const std::vector<std::string> two{"A", "B"};
    CHECK(larecomp::damaged::ModText(two).find("from the mod A or B, so") != std::string::npos);
}

}  // namespace

int main() {
    mc::modloader::UseTestArchiveKey();
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "larecomp_damaged_file_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    TestStreams();
    TestStall();
    TestFiles(dir);
    std::filesystem::remove_all(dir);
    std::printf(g_failures == 0 ? "PASSED\n" : "FAILED\n");
    return g_failures == 0 ? 0 : 1;
}

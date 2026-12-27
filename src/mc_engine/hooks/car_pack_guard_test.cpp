// The rule of car_pack_guard.h on a made-up guest memory: no game, no SDK.
#include "car_pack_guard.h"

#include <cstdint>
#include <cstdio>
#include <map>

namespace {

struct Memory {
    std::map<uint32_t, uint32_t> words;
    uint32_t Read(uint32_t address) const {
        const auto found = words.find(address);
        return found == words.end() ? 0 : found->second;
    }
    void Write(uint32_t address, uint32_t value) { words[address] = value; }
    // One mapped block.
    bool Usable(uint32_t address, uint32_t bytes) const { return address >= 0x40000000u && address + bytes <= 0x40100000u; }
};

int failed = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failed;
    }
}

constexpr uint32_t kPack = 0x40000100u, kTexture = 0x40000200u, kNotTexture = 0x40000300u;

}  // namespace

int main() {
    using namespace mcla::hooks::car_pack;
    Memory mem;
    mem.words[kTexture] = 0x82012345u;      // a vtable of the game
    mem.words[kNotTexture] = 0xCDCDCDCDu;  // memory that was given to something else

    check(IsReleasable(mem, kTexture), "a texture is released");
    check(!IsReleasable(mem, 0xFFFFFFFEu), "the value of the crash report");
    check(!IsReleasable(mem, 6u), "a low address");
    check(!IsReleasable(mem, kTexture + 2), "not word aligned");
    check(!IsReleasable(mem, 0x40200000u), "not mapped");
    check(!IsReleasable(mem, 0x400FFFFCu), "its count lies past the mapping");
    check(!IsReleasable(mem, kNotTexture), "no vtable of the game");

    mem.words[kPack + 20] = kTexture;
    mem.words[kPack + 24] = 0;
    mem.words[kPack + 28] = 0xFFFFFFFEu;
    uint32_t offset = 0, value = 0;
    const auto bad = [&](uint32_t o, uint32_t v) { offset = o, value = v; };
    check(ClearBadTextures(mem, kPack, bad) == 1, "one member is cleared");
    check(offset == 28 && value == 0xFFFFFFFEu, "and it is named");
    check(mem.Read(kPack + 28) == 0, "the game finds nothing there");
    check(mem.Read(kPack + 20) == kTexture, "a good texture stays");
    check(ClearBadTextures(mem, kPack, bad) == 0, "a second look finds nothing");

    mem.words[kPack + 20] = kNotTexture;
    mem.words[kPack + 24] = 7u;
    mem.words[kPack + 28] = kTexture;
    check(ClearBadTextures(mem, kPack, bad) == 2, "both other members are looked at");
    check(mem.Read(kPack + 28) == kTexture, "and the third stays");

    if (!failed) std::printf("car_pack_guard: all checks passed\n");
    return failed ? 1 : 0;
}

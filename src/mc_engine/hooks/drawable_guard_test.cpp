// The rule of drawable_guard.h on a made-up guest memory: no game, no SDK.
#include "drawable_guard.h"

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace {

struct Memory {
    std::map<uint32_t, uint32_t> words;
    uint32_t Read(uint32_t address) const {
        const auto found = words.find(address);
        return found == words.end() ? 0 : found->second;
    }
    void Write(uint32_t address, uint32_t value) { words[address] = value; }
    // One mapped block, and the game's image word that holds the buffer count.
    bool Usable(uint32_t address, uint32_t bytes) const {
        return address >= 0x40000000u && uint64_t(address) + bytes <= 0x40100000u;
    }
};

constexpr uint32_t kDrawable = 0x40000100u, kLod = 0x40000200u, kModels = 0x40000300u, kModel = 0x40000400u,
                   kGeometries = 0x40000500u, kGeometry = 0x40000600u, kVertex = 0x40000700u, kIndex = 0x40000800u;
constexpr uint32_t kVtable = 0x8200DC0Cu;

Memory Model() {
    Memory mem;
    auto& w = mem.words;
    w[mcla::hooks::drawable_guard::kBufferCount] = 2;
    w[kDrawable] = kVtable;
    w[kDrawable + 8] = kLod;
    w[kLod] = kModels;
    w[kLod + 4] = 0x00010001u;  // u16 count, u16 capacity
    w[kModels] = kModel;
    w[kModel] = kVtable;
    w[kModel + 4] = kGeometries;
    w[kModel + 8] = 0x00010001u;
    w[kModel + 16] = 0x40000900u;
    w[kGeometries] = kGeometry;
    w[kGeometry] = kVtable;
    for (uint32_t i = 0; i < 2; ++i) {
        w[kGeometry + 12 + 4 * i] = kVertex + 0x20 * i;
        w[kGeometry + 28 + 4 * i] = kIndex + 0x20 * i;
    }
    w[kVertex] = w[kVertex + 0x20] = kVtable;
    w[kIndex] = w[kIndex + 0x20] = kVtable;
    return mem;
}

int g_failures = 0;

// One word of a sound model changed to `value`; `cleared` is the word the guard must clear for it.
void Broken(const char* name, uint32_t at, uint32_t value, uint32_t cleared) {
    Memory mem = Model();
    mem.words[at] = value;
    std::vector<uint32_t> reported;
    const int count = mcla::hooks::drawable_guard::ClearBroken(
        mem, kDrawable, [&](const char*, uint32_t holder, uint32_t offset, uint32_t) { reported.push_back(holder + offset); });
    if (count != 1 || reported != std::vector<uint32_t>{cleared} || mem.Read(cleared) != 0) {
        std::printf("FAIL %s: cleared %d\n", name, count);
        ++g_failures;
    }
}

}  // namespace

int main() {
    {
        Memory mem = Model();
        const auto before = mem.words;
        const int count = mcla::hooks::drawable_guard::ClearBroken(mem, kDrawable,
                                                                   [](const char*, uint32_t, uint32_t, uint32_t) {});
        bool same = count == 0;
        for (const auto& [address, value] : mem.words) same &= !before.contains(address) ? value == 0 : before.at(address) == value;
        if (!same) {
            std::printf("FAIL a sound model was touched\n");
            ++g_failures;
        }
    }
    // The word of the crash report, at every place the destructor takes an address from.
    constexpr uint32_t kWord = 0x00D28201u;
    Broken("level of detail", kDrawable + 8, kWord, kDrawable + 8);
    Broken("model list", kLod, kWord, kLod);
    Broken("model", kModels, kWord, kModels);
    Broken("geometry list", kModel + 4, kWord, kModel + 4);
    Broken("geometry", kGeometries, kWord, kGeometries);
    Broken("vertex buffer", kGeometry + 12, kWord, kGeometry + 12);
    Broken("index buffer", kGeometry + 32, kWord, kGeometry + 32);
    Broken("model block", kModel + 16, kWord, kModel + 16);
    Broken("geometry block", kGeometry + 56, kWord, kGeometry + 56);
    Broken("drawable object", kDrawable + 44, kWord, kDrawable + 44);
    // A good address whose object was written over.
    Broken("a geometry's vtable", kGeometry, 0x3F800000u, kGeometries);
    Broken("a vertex buffer's vtable", kVertex + 0, 0, kGeometry + 12);
    // The word of a second report, where a model keeps a geometry: not even an address of a word.
    Broken("geometry, second report", kGeometries, 0xB6D60E6Fu, kGeometries);
    // Mapped memory that starts like an object, at an address no object has.
    Broken("geometry, not on a word", kGeometries, kGeometry + 3, kGeometries);
    if (g_failures == 0) std::printf("drawable_guard_test passed\n");
    return g_failures ? 1 : 0;
}

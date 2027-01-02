// The rule of picture_copy_guard.h on a made-up guest memory: no game, no SDK.
#include "picture_copy_guard.h"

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
};

constexpr uint32_t kTexture = 0x40000000u, kImage = 0x40000100u, kSmall = 0x40000200u, kSmallest = 0x40000300u,
                   kFace = 0x40000400u, kFaceSmall = 0x40000500u;

// A picture of two layers with smaller versions, all with pixels.
Memory Picture() {
    Memory mem;
    auto& w = mem.words;
    w[kImage] = (512u << 16) | 512u;
    for (const uint32_t level : {kImage, kSmall, kSmallest, kFace, kFaceSmall}) w[level + 16] = level + 0x1000u;
    w[kImage + 24] = kSmall;
    w[kSmall + 24] = kSmallest;
    w[kImage + 28] = kFace;
    w[kFace + 24] = kFaceSmall;
    return mem;
}

int g_failures = 0;
void Check(bool ok, const char* name) {
    if (!ok) {
        std::printf("FAIL %s\n", name);
        ++g_failures;
    }
}

}  // namespace

int main() {
    namespace rule = mcla::hooks::picture_copy;
    Check(rule::HasPixels(Picture(), kImage), "a whole picture is copied");
    Check(rule::HasPixels(Picture(), 0), "no picture is the game's business");
    const struct {
        const char* name;
        uint32_t level;
    } missing[] = {{"the picture", kImage},
                   {"a smaller version", kSmallest},
                   {"a second layer", kFace},
                   {"a smaller version of a second layer", kFaceSmall}};
    for (const auto& one : missing) {
        Memory mem = Picture();
        mem.words[one.level + 16] = 0;
        Check(!rule::HasPixels(mem, kImage), one.name);
    }
    {
        Memory mem = Picture();
        mem.words[kSmallest + 24] = kImage;  // a chain that never ends
        mem.words[kFace + 28] = kImage;
        Check(rule::HasPixels(mem, kImage), "a looped chain ends");
    }
    {
        Memory mem = Picture();
        for (uint32_t i = 0; i < 6; ++i) mem.words[kImage + rule::kColourFrom[i]] = 0x3F800000u + i;
        rule::CopyColourRange(mem, kTexture, kImage);
        bool same = true;
        for (uint32_t i = 0; i < 6; ++i) same &= mem.Read(kTexture + 40 + 4 * i) == 0x3F800000u + i;
        Check(same, "the texture still gets the colour range");
    }
    {
        rule::Sizes sizes;
        Check(sizes.First(512, 512) && !sizes.First(512, 512) && sizes.First(256, 256), "one line a size");
        for (uint32_t i = 1; i <= 6; ++i) Check(sizes.First(i, i), "eight sizes are told");
        Check(!sizes.First(7, 7), "no more than eight");
    }
    if (g_failures == 0) std::printf("picture_copy_guard_test passed\n");
    return g_failures ? 1 : 0;
}

// The rules of freed_textures.h over a made-up guest memory. No game and no SDK.
#include "freed_textures.h"

#include <cstdio>
#include <map>
#include <set>

using mc::freed_textures::kCurrentTexture;
using mc::freed_textures::Registry;
using mc::freed_textures::Slot;

namespace {

int checks = 0;
int failures = 0;

void Check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

constexpr uint32_t kReadWrite = 3, kCommitted = 2;

struct Memory {
    std::map<uint32_t, uint32_t> words;  // what is mapped
    std::set<uint32_t> decommitted;      // mapped, still reported read and write, but no longer committed
    int faults = 0;                      // accesses of unmapped or decommitted words through Read and Write
    uint32_t Read(uint32_t address) {
        if (words.count(address) && !decommitted.count(address)) return words[address];
        ++faults;
        return 0;
    }
    void Write(uint32_t address, uint32_t value) { words[address] = value; }
    bool Writable(uint32_t address) {
        const bool mapped = words.count(address) != 0;
        return mc::freed_textures::PageUsable(mapped ? kReadWrite : 0, decommitted.count(address) ? 0 : kCommitted,
                                              kReadWrite, kCommitted);
    }
};

constexpr uint32_t kDying = 0x1000, kOther = 0x2000;

// A bind as the hook sees it: recorded, then stored by the game.
void Bind(Registry& registry, Memory& mem, uint32_t slot, uint32_t texture) {
    registry.Bound(mem, slot, texture);
    mem.Write(slot, texture);
}

}  // namespace

int main() {
    {
        Memory mem;
        mem.Write(0x500, 0x4000);
        Check(Slot(mem, 0x500, 1) == 0x4000, "the first slot is the array");
        Check(Slot(mem, 0x500, 3) == 0x4008, "slots are words");
        Check(Slot(mem, 0x500, 0) == 0, "no index, no slot");
    }
    {
        Memory mem;
        Registry registry;
        Bind(registry, mem, 0x100, kDying);
        Bind(registry, mem, 0x200, kDying);
        Bind(registry, mem, 0x300, kOther);
        mem.Write(kCurrentTexture, kDying);
        Check(registry.Dying(mem, kDying) == 3, "both slots and the current texture are counted");
        Check(mem.Read(0x100) == 0 && mem.Read(0x200) == 0, "every slot holding it is emptied");
        Check(mem.Read(kCurrentTexture) == 0, "the current texture is emptied");
        Check(mem.Read(0x300) == kOther, "another texture's slot is left alone");
        mem.Write(0x100, kDying);  // the address is a texture again, in a slot nobody recorded since
        Check(registry.Dying(mem, kDying) == 0 && mem.Read(0x100) == kDying, "a destroyed texture's slots are forgotten");
        mem.Write(kCurrentTexture, kOther);
        Check(registry.Dying(mem, kDying) == 0 && mem.Read(kCurrentTexture) == kOther, "another current texture is left alone");
    }
    {
        Memory mem;
        Registry registry;
        Bind(registry, mem, 0x100, kDying);
        Bind(registry, mem, 0x100, kOther);
        Check(registry.Dying(mem, kDying) == 0 && mem.Read(0x100) == kOther, "a rebound slot is left alone");
        Check(registry.Dying(mem, kOther) == 1 && mem.Read(0x100) == 0, "and is emptied for its new texture");
    }
    {
        Memory mem;
        Registry registry;
        Bind(registry, mem, 0x100, kDying);
        mem.words.erase(0x100);  // the parameter block was freed and unmapped
        mem.Write(kCurrentTexture, 0);
        Check(registry.Dying(mem, kDying) == 0 && !mem.faults && !mem.words.count(0x100), "unmapped memory is not touched");
        Bind(registry, mem, 0x200, kDying);
        mem.Write(0x200, 0x12345678u);  // freed and used for something else
        Check(registry.Dying(mem, kDying) == 0 && mem.Read(0x200) == 0x12345678u, "reused memory is not written");
    }
    {
        Memory mem;
        Registry registry;
        Bind(registry, mem, 0x100, 0);
        Check(registry.Slots() == 0, "an empty bind records nothing");
        Check(registry.Dying(mem, 0) == 0, "an empty bind holds nothing");
    }
    {
        Memory mem;
        Registry registry;
        for (uint32_t i = 1; i <= 100; ++i)
            Bind(registry, mem, 0x100, i * 0x10);
        Check(registry.Slots() == 1, "a slot bound through many textures is one entry");
        Bind(registry, mem, 0x100, 0);
        Check(registry.Slots() == 0, "a slot bound empty is no entry");
    }
    {
        Memory mem;
        Registry registry;
        Bind(registry, mem, 0x100, kDying);
        Bind(registry, mem, 0x200, kDying);
        Bind(registry, mem, 0x300, kDying);
        Bind(registry, mem, 0x100, kOther);  // the first leaves; the last takes its place
        Bind(registry, mem, 0x300, kOther);  // and leaves from there
        Bind(registry, mem, 0x100, kDying);
        Check(registry.Slots() == 3, "three slots, three entries");
        Check(registry.Dying(mem, kDying) == 2 && !mem.Read(0x100) && !mem.Read(0x200), "what still holds it is emptied");
        Check(mem.Read(0x300) == kOther && registry.Slots() == 1, "the other texture's slot and entry stay");
        Check(registry.Dying(mem, kOther) == 1 && !mem.Read(0x300) && registry.Slots() == 0, "and go with it");
    }
    {
        // A long drive: 2000 slots live at any time, each frees or reuses its memory without a bind.
        Memory mem;
        Registry registry;
        constexpr uint32_t kLive = 2000, kSteps = 200000;
        auto at = [](uint32_t i) { return 0x10000u + i * 4; };
        size_t most = 0;
        for (uint32_t i = 0; i < kSteps; ++i) {
            if (i >= kLive) {
                const uint32_t old = i - kLive;
                if (old % 3) mem.words.erase(at(old));      // the block was freed
                else mem.Write(at(old), 0x12345678u);        // or used for something else
            }
            Bind(registry, mem, at(i), 0x1000 + (i % 7) * 0x10);
            if (registry.Slots() > most) most = registry.Slots();
        }
        Check(most < 3 * kLive, "the entries stay within a small multiple of the slots that still hold");
        Check(!mem.faults, "looking at old entries touches no unmapped word");
        int emptied = 0;
        for (uint32_t t = 0; t < 7; ++t) emptied += registry.Dying(mem, 0x1000 + t * 0x10);
        Check(emptied == static_cast<int>(kLive), "no slot that still held its texture was dropped");
        bool all = true;
        for (uint32_t i = kSteps - kLive; i < kSteps; ++i) all = all && mem.Read(at(i)) == 0;
        Check(all && registry.Slots() == 0, "and each of them was emptied");
        for (uint32_t i = 0; i < kSteps - kLive; i += 3)
            all = all && mem.Read(at(i)) == 0x12345678u;
        Check(all, "reused memory is not written");
    }
    {
        // A decommitted page keeps its read and write protection: its slots are neither read nor written.
        Memory mem;
        Registry registry;
        for (uint32_t i = 0; i < 64; ++i) Bind(registry, mem, 0x100 + i * 4, kDying);
        for (uint32_t i = 0; i < 64; ++i) mem.decommitted.insert(0x100 + i * 4);
        for (uint32_t i = 0; i < 64; ++i) Bind(registry, mem, 0x1000 + i * 4, kOther);  // looks at old entries
        Check(!mem.faults, "looking at old entries reads no decommitted page");
        Check(registry.Slots() < 128, "and drops them");
        Check(registry.Dying(mem, kDying) == 0 && !mem.faults, "nor does destruction");
    }
    {
        // A slot left pointing at memory that now holds something else.
        Memory mem;
        using mc::freed_textures::Releasable;
        mem.Write(kDying, 0x8200A45Cu);
        mem.Write(kDying + 8, 1);
        Check(Releasable(mem, kDying), "a texture is released");
        mem.Write(kOther, 0xBCC28100u);  // a pointer where a vtable was
        mem.Write(kOther + 8, 0);
        Check(!Releasable(mem, kOther), "memory given to something else is not");
        mem.Write(kOther, 0xCDCDCDCDu);
        Check(!Releasable(mem, kOther), "nor a fresh block");
        Check(!Releasable(mem, 0x3000), "nor an address that is not mapped");
        mem.Write(0x4000, 0x8200A45Cu);
        Check(!Releasable(mem, 0x4000), "nor one whose count is not mapped");
        mem.decommitted.insert(kDying);
        Check(!Releasable(mem, kDying), "nor a decommitted page");
        Check(!mem.faults, "and none of this faults");
    }
    std::printf("freed textures: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

// The rules of freed_textures.h over a made-up guest memory. No game and no SDK.
#include "freed_textures.h"

#include <cstdio>
#include <map>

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

struct Memory {
    std::map<uint32_t, uint32_t> words;  // what is mapped
    int faults = 0;                      // accesses of unmapped words through Read and Write
    uint32_t Read(uint32_t address) {
        if (words.count(address)) return words[address];
        ++faults;
        return 0;
    }
    void Write(uint32_t address, uint32_t value) { words[address] = value; }
    bool Writable(uint32_t address) { return words.count(address) != 0; }
};

constexpr uint32_t kDying = 0x1000, kOther = 0x2000;

// A bind as the hook sees it: recorded, then stored by the game.
void Bind(Registry& registry, Memory& mem, uint32_t slot, uint32_t texture) {
    registry.Bound(slot, texture);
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
    std::printf("freed textures: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

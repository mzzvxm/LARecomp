// The rules of the car damage texture registry (car_damage_texture.h), over a
// made-up guest memory. No game and no SDK.
#include "car_damage_texture.h"

#include <cstdio>
#include <map>

using mc::car_damage::kObjectTexture;
using mc::car_damage::kObjectVtable;
using mc::car_damage::kTextureVtable;
using mc::car_damage::Registry;
using mc::car_damage::TypeTexture;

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
    std::map<uint32_t, uint32_t> words;
    uint32_t Read(uint32_t address) { return words.count(address) ? words[address] : 0; }
    void Write(uint32_t address, uint32_t value) { words[address] = value; }
    bool Readable(uint32_t address) { return words.count(address) != 0; }
};

constexpr uint32_t kOld = 0x1000, kNew = 0x2000;
constexpr uint32_t kCar = 0x10000, kConfig = 0x11000, kGfxType = 0x12000, kRecord = 0x13000;
constexpr uint32_t kFirst = 0x14000, kSecond = 0x15000, kFirstResource = 0x16000, kSecondResource = 0x17000;

// A damage object as the game builds it, holding `texture`.
void Build(Memory& mem, uint32_t object, uint32_t texture) {
    mem.Write(object, kObjectVtable);
    mem.Write(object + kObjectTexture, texture);
}

Memory World() {
    Memory mem;
    mem.Write(kOld, kTextureVtable);
    mem.Write(kNew, kTextureVtable);
    return mem;
}

uint32_t Held(Memory& mem, uint32_t object) {
    return mem.Read(object + kObjectTexture);
}

void Destroy(Registry& registry, Memory& mem, uint32_t texture) {
    if (registry.Dying(texture)) registry.Clear(mem, texture);
    mem.Write(texture,
              0x82008F04u);  // the base class's table, as the destructor leaves it
}

void AddAndDestroy() {
    Memory mem = World();
    Registry registry;
    Build(mem, 0x100000, kOld);
    Build(mem, 0x200000, kOld);
    Build(mem, 0x300000, kNew);
    registry.Add(mem, 0x100000);
    registry.Add(mem, 0x200000);
    registry.Add(mem, 0x300000);
    Check(Held(mem, 0x100000) == kOld, "a live texture is kept at set-up");
    Check(registry.Dying(kOld), "a texture that is held is reported");
    registry.Clear(mem, kOld);
    Check(Held(mem, 0x100000) == 0 && Held(mem, 0x200000) == 0, "every holder of a dying texture is cleared");
    Check(Held(mem, 0x300000) == kNew, "a holder of another texture is left alone");
    Check(!registry.Dying(0x9000), "a texture nothing holds needs no wait");
}

void SetUpBetweenReleaseAndTeardown() {
    Memory mem = World();
    Registry registry;
    // The set-up takes the old texture before its destructor runs.
    Build(mem, 0x100000, kOld);
    registry.Add(mem, 0x100000);
    Destroy(registry, mem, kOld);
    Check(Held(mem, 0x100000) == 0, "a set-up before the teardown is cleared by it");
    // The type still names the dying texture until it is reloaded.
    registry.Renew(mem, 0x100000, kOld, true);
    Check(Held(mem, 0x100000) == 0, "a draw does not take back a destroyed texture");
    // A set-up while the destructor runs, or after it.
    Memory during = World();
    Registry second;
    Check(!second.Dying(kOld), "nothing holds it yet");
    Build(during, 0x400000, kOld);
    second.Add(during, 0x400000);
    Check(Held(during, 0x400000) == 0, "a set-up during the destructor does not take the texture");
    // The reload hands out a new one.
    registry.Renew(mem, 0x100000, kNew, true);
    Check(Held(mem, 0x100000) == kNew, "a draw takes the type's new texture");
    Destroy(registry, mem, kNew);
    Check(Held(mem, 0x100000) == 0, "a renewed pointer is cleared like a first one");
}

void AddressUsedAgain() {
    Memory mem = World();
    Registry registry;
    Destroy(registry, mem, kOld);
    mem.Write(kOld, kTextureVtable);
    registry.Constructed(kOld);
    Build(mem, 0x100000, kOld);
    registry.Add(mem, 0x100000);
    Check(Held(mem, 0x100000) == kOld, "a texture built at a destroyed one's address is good");
}

void NotATexture() {
    Memory mem = World();
    Registry registry;
    Build(mem, 0x100000, kOld);
    registry.Add(mem, 0x100000);
    registry.Renew(mem, 0x100000, 0xCDCD0000u, true);
    Check(Held(mem, 0x100000) == 0, "an address that cannot be read is not taken");
    mem.Write(0x5000, 0xCDCDCDCDu);
    registry.Renew(mem, 0x100000, 0x5000, true);
    Check(Held(mem, 0x100000) == 0, "memory that is no texture is not taken");
    registry.Renew(mem, 0x100000, kNew, true);
    registry.Renew(mem, 0x100000, 0, true);
    Check(Held(mem, 0x100000) == 0, "a type with no texture gives the default");
    registry.Renew(mem, 0x100000, kNew, true);
    registry.Renew(mem, 0x100000, 0, false);
    Check(Held(mem, 0x100000) == kNew, "a draw without its car keeps a live texture");
}

void ObjectGoneFirst() {
    Memory mem = World();
    Registry registry;
    Build(mem, 0x100000, kOld);
    registry.Add(mem, 0x100000);
    registry.Remove(0x100000);
    Check(!registry.Dying(kOld), "a removed object holds nothing");
    registry.Constructed(kOld);
    // Freed without its destructor, and the memory used for something else.
    Build(mem, 0x200000, kOld);
    registry.Add(mem, 0x200000);
    mem.Write(0x200000, 0x12345678u);
    Destroy(registry, mem, kOld);
    Check(Held(mem, 0x200000) == kOld, "memory that is no damage object any more is not written");
    Check(!registry.Dying(kOld), "and it is forgotten");
}

void TheTypesTexture() {
    Memory mem = World();
    mem.Write(kCar + 1020, 0x100000);
    mem.Write(kCar + 20, kConfig);
    mem.Write(kConfig + 80, kGfxType);
    mem.Write(kGfxType + 32, kRecord);
    mem.Write(kRecord + 6636, 3);
    mem.Write(kRecord + 6612, kFirst);
    mem.Write(kRecord + 6616, kSecond);
    mem.Write(kFirst, kFirstResource);
    mem.Write(kSecond, kSecondResource);
    mem.Write(kFirst + 8, 0x30000000u);
    mem.Write(kSecond + 8, 0x30000000u);
    mem.Write(kFirstResource + 24, kNew);
    mem.Write(kSecondResource + 24, kOld);
    Check(TypeTexture(mem, kCar, 0x100000) == kNew, "the first version wins when resident");
    mem.Write(kFirst + 8, 0x10000000u);
    Check(TypeTexture(mem, kCar, 0x100000) == kOld, "else the second");
    mem.Write(kSecond + 8, 0);
    Check(TypeTexture(mem, kCar, 0x100000) == 0, "none resident");
    mem.Write(kFirst + 8, 0x30000000u);
    mem.Write(kRecord + 6636, 2);
    Check(TypeTexture(mem, kCar, 0x100000) == 0, "a type still loading");
    mem.Write(kRecord + 6636, 3);
    Check(TypeTexture(mem, kCar, 0x999000) == 0, "another car's damage object");
    Check(TypeTexture(mem, 0, 0x100000) == 0, "no car");
}

}  // namespace

int main() {
    AddAndDestroy();
    SetUpBetweenReleaseAndTeardown();
    AddressUsedAgain();
    NotATexture();
    ObjectGoneFirst();
    TheTypesTexture();
    std::printf("car damage texture: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

// The rule of owned_car_mark.h over made-up car slots. No game and no SDK.
#include "owned_car_mark.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kCarSize = 8176, kName = 8109, kSlots = 40;

int checks = 0;
int failures = 0;

void Check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

bool Known(const char* name) { return std::strncmp(name, "vp_known", 32) == 0; }

// Slots filled with a pattern, so that a byte written anywhere else shows.
struct Slots {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(size_t(kSlots) * kCarSize, 0xA5);
    uint8_t* Car(uint32_t slot) { return bytes.data() + size_t(slot) * kCarSize; }
    void Put(uint32_t slot, const char* name, uint32_t mark) {
        std::memset(Car(slot) + kName, 0, 32);
        std::memcpy(Car(slot) + kName, name, std::strlen(name));
        const uint8_t word[4] = {uint8_t(mark >> 24), uint8_t(mark >> 16), uint8_t(mark >> 8), uint8_t(mark)};
        std::memcpy(Car(slot) + owned_cars::kCarOwnedMark, word, 4);
    }
    uint32_t Mark(uint32_t slot) {
        const uint8_t* p = Car(slot) + owned_cars::kCarOwnedMark;
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    }
    uint32_t Run(uint32_t count) { return owned_cars::MarkOwnedCars(bytes.data(), count, kCarSize, kName, Known); }
};

}  // namespace

int main() {
    {
        Slots s;
        for (uint32_t i = 0; i < kSlots; ++i) s.Put(i, "vp_known", 1);
        const std::vector<uint8_t> before = s.bytes;
        Check(s.Run(kSlots) == 0, "a save that is all right marks nothing");
        Check(s.bytes == before, "a save that is all right is left as it was, byte for byte");
    }
    {
        Slots s;
        for (uint32_t i = 0; i < 5; ++i) s.Put(i, "vp_known", 1);
        s.Put(1, "vp_known", 0);
        s.Put(3, "vp_known", 0);
        std::vector<uint8_t> want = s.bytes;
        want[size_t(1) * kCarSize + owned_cars::kCarOwnedMark + 3] = 1;
        want[size_t(3) * kCarSize + owned_cars::kCarOwnedMark + 3] = 1;
        Check(s.Run(5) == 2, "two cars without the mark are counted");
        Check(s.bytes == want, "only the mark of those two changes");
        Check(s.Mark(1) == 1 && s.Mark(3) == 1, "the mark is a big-endian 1");
        Check(s.Run(5) == 0, "a second run finds nothing");
    }
    {
        Slots s;
        s.Put(0, "", 0);
        s.Put(1, "vp_from_a_mod_that_is_gone", 0);
        const std::vector<uint8_t> before = s.bytes;
        Check(s.Run(2) == 0 && s.bytes == before, "an empty slot and an unknown model are left alone");
    }
    {
        Slots s;
        for (uint32_t i = 0; i < kSlots; ++i) s.Put(i, "vp_known", 0);
        const std::vector<uint8_t> before = s.bytes;
        Check(s.Run(0) == 0 && s.bytes == before, "no owned car, nothing touched");
        Check(s.Run(35) == 35, "owned slots past the thirtieth are marked");
        Check(s.Mark(30) == 1 && s.Mark(34) == 1, "slots 30 and 34 carry the mark");
        Check(s.Mark(35) == 0 && s.Mark(39) == 0, "slots at and past the count are left alone");
    }
    {
        Slots s;
        s.Put(0, "vp_known", 0x01000000);
        const std::vector<uint8_t> before = s.bytes;
        Check(s.Run(1) == 0 && s.bytes == before, "a word that is not zero is left as it is");
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

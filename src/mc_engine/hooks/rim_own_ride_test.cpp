// The rule of rim_own_ride.h over made-up customization blocks. No game and no SDK.
#include "rim_own_ride.h"

#include <cstdio>
#include <vector>

namespace {

using namespace rim_index;

int checks = 0;
int failures = 0;

void Check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

std::vector<uint8_t> Block(uint8_t high, uint8_t mark, uint8_t low) {
    std::vector<uint8_t> b(0x900, 0x5A);
    b[kHigh] = high;
    b[kMarkByte] = mark;
    b[kLow] = low;
    return b;
}

}  // namespace

int main() {
    {
        // wheel 300 of the player's car; the import left "the car's own" and cleared the mark
        const auto own = Block(1, kMark, 44);
        auto read = Block(0, 0, kByName);
        Check(KeepOwnRim(read.data(), own.data()), "an extended wheel is given back");
        Check(read == own, "its three bytes and nothing else");
    }
    {
        // wheel 255 itself is extended too: low byte 0xFF with the mark
        const auto own = Block(0, kMark, kByName);
        auto read = Block(0, 0, kByName);
        Check(KeepOwnRim(read.data(), own.data()) && read == own, "wheel 255 is given back");
    }
    {
        const auto own = Block(0, 0, 175);
        auto read = Block(0, 0, 175);
        const auto before = read;
        Check(!KeepOwnRim(read.data(), own.data()) && read == before, "a wheel under 255 is left as read");
    }
    {
        const auto own = Block(0, 0, kByName);
        auto read = Block(0, 0, kByName);
        const auto before = read;
        Check(!KeepOwnRim(read.data(), own.data()) && read == before, "the car's own wheel stays that");
    }
    {
        // the stream names a wheel: it is not the case this is for
        const auto own = Block(1, kMark, 44);
        auto read = Block(0, 0, 12);
        const auto before = read;
        Check(!KeepOwnRim(read.data(), own.data()) && read == before, "a wheel the stream did carry is kept");
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

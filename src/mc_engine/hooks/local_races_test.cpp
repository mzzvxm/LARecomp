#include "mc_engine/hooks/local_races.h"

#include <array>
#include <cstdio>

namespace {

bool Check(uint8_t count, uint32_t second, uint32_t third, uint8_t expected) {
    std::array<uint8_t, 8> list{1, 2, 3, 4, 0, count, 0, 5};
    auto wanted = list;
    wanted[5] = expected;
    std::array<uint8_t, 24> entries{};
    entries.fill(0xff);
    const uint32_t indices[] = {37, second, third};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j) {
            entries[8 * i + 4 + j] = static_cast<uint8_t>(indices[i] >> (24 - 8 * j));
        }
    }
    const auto removed = mc::local_races::TrimEmptyTail(list.data(), entries.data());
    if (removed == count - expected && list == wanted &&
        mc::local_races::TrimEmptyTail(list.data(), entries.data()) == 0) return true;
    std::fprintf(stderr, "count %u, expected %u, got %u\n", count, expected, list[5]);
    return false;
}

}  // namespace

int main() {
    constexpr uint32_t empty = 0xffffffffu;
    return Check(3, empty, empty, 1) && Check(3, 0, empty, 2) && Check(3, 4, 255, 3) &&
           Check(2, empty, 5, 1) && Check(1, empty, empty, 1) && Check(0, empty, empty, 0) ? 0 : 1;
}

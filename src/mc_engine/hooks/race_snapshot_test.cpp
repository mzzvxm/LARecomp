// The race snapshot with more cars than the game's lists hold (race_snapshot.h).
// No game: the object, what follows it and our block are one array here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "race_snapshot.h"

using namespace mc::race_snapshot;

namespace {

int failures = 0;

void Check(bool ok, const char* what, int cars) {
    if (ok) return;
    ++failures;
    std::printf("FAILED with %d cars: %s\n", cars, what);
}

constexpr uint32_t kObjectSize = 2624;
constexpr uint32_t kAfterLists = kFinishList + kGameRecords * kRecordSize;  // 1808
constexpr uint32_t kObject = 0;
constexpr uint32_t kExtra = 8192;

// Fills both lists for `cars` cars as the game's loops do, then reads them back.
void Race(int cars) {
    std::vector<uint8_t> memory(kExtra + kExtraSize + 512, 0xEE);
    for (uint32_t list : {kStartList, kFinishList}) {
        uint32_t record = kObject + list;
        for (int car = 0; car < cars; ++car, record += kRecordSize) {
            const uint32_t at = Record(kObject, list, record, kExtra);
            std::memset(&memory[at], (list == kStartList ? 1 : 101) + car, kRecordSize);
        }
    }
    for (uint32_t list : {kStartList, kFinishList}) {
        uint32_t record = kObject + list;
        for (int car = 0; car < cars; ++car, record += kRecordSize) {
            const uint32_t at = Record(kObject, list, record, kExtra);
            const uint8_t want = uint8_t((list == kStartList ? 1 : 101) + car);
            Check(memory[at] == want && memory[at + kRecordSize - 1] == want, "a car's record is its own", cars);
            if (car < int(kGameRecords)) Check(at == record, "the first eight stay where the game has them", cars);
        }
    }
    bool untouched = true;
    for (uint32_t i = kAfterLists; i < kExtra; ++i) untouched &= memory[i] == 0xEE;
    Check(untouched, "nothing after the lists is written, in the object or past it", cars);
    bool end = true;
    for (size_t i = kExtra + kExtraSize; i < memory.size(); ++i) end &= memory[i] == 0xEE;
    Check(end, "nothing past our block is written", cars);
}

}  // namespace

int main() {
    static_assert(kAfterLists == 1808 && kAfterLists < kObjectSize);
    for (int cars : {1, 8, 9, 15, 16, 17, 31, 32}) Race(cars);

    // More cars than the block holds, or no block at all: still nowhere it shouldn't.
    const uint32_t past = kObject + kFinishList + 40 * kRecordSize;
    Check(Record(kObject, kFinishList, past, kExtra) + kRecordSize <= kExtra + kExtraSize, "a 41st car stays in the block", 41);
    Check(Record(kObject, kFinishList, past, 0) == kObject + kFinishList + 7 * kRecordSize,
          "without a block the eighth record is used again", 41);

    if (failures) return 1;
    std::printf("race snapshot: all passed\n");
    return 0;
}

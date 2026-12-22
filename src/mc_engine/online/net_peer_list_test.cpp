// Host check of the send-list rules (net_peer_list.h). Build larecomp_net_peer_list_test and run it; exit 0 = passed.
#include "net_peer_list.h"

#include <cstdio>
#include <vector>

namespace {
using namespace larecomp::net_peer_list;
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", what);
    }
}

// A model of the list: a heap block of `capacity` records and the guard bytes behind it. Append() is the game's
// sub_82298C20 (count++, write at index count), optionally behind the bound.
struct List {
    uint32_t capacity;
    uint32_t count = 0;
    uint32_t overflow = 0;  // records written past the block
    bool bounded;
    explicit List(uint32_t cap, bool bound) : capacity(cap), bounded(bound) {}
    bool Append() {
        if (bounded && !CanAppend(count, capacity)) return false;
        if (count >= capacity) ++overflow;
        ++count;
        return true;
    }
};
}  // namespace

int main() {
    Check(kRecordBytes == 20, "records are 20 bytes");
    Check(kGameCapacity == 15, "the game builds the list for 15");
    Check(kCapacity >= kRemoteSlots, "the list holds one record per remote slot of a 31-player room");

    // The game as shipped: 30 remote players, room for 15, no bound.
    List stock(kGameCapacity, false);
    for (uint32_t i = 0; i < kRemoteSlots; ++i) stock.Append();
    Check(stock.overflow == kRemoteSlots - kGameCapacity, "stock list overflows by 15 records with 30 remote players");

    List sixteen(kGameCapacity, false);
    for (uint32_t i = 0; i < 16; ++i) sixteen.Append();
    Check(sixteen.overflow == 1, "stock list overflows already at the 16th remote player");

    // With the capacity fixed: all 30 fit, none written past the block.
    List fixed(kCapacity, true);
    uint32_t refused = 0;
    for (uint32_t i = 0; i < kRemoteSlots; ++i)
        if (!fixed.Append()) ++refused;
    Check(fixed.count == kRemoteSlots && fixed.overflow == 0 && refused == 0, "30 remote players fit in the fixed list");

    // With only the bound (the capacity left at 15): the 16th is refused, nothing is written past the block.
    List bound_only(kGameCapacity, true);
    refused = 0;
    for (uint32_t i = 0; i < kRemoteSlots; ++i)
        if (!bound_only.Append()) ++refused;
    Check(bound_only.count == kGameCapacity && bound_only.overflow == 0 && refused == kRemoteSlots - kGameCapacity,
          "the bound alone refuses the 16th..30th record and writes nothing past the block");

    // Even a bad capacity (never built) refuses.
    Check(!CanAppend(0, 0), "a list with no capacity takes nothing");
    Check(CanAppend(0, 1) && !CanAppend(1, 1) && CanAppend(29, 30) && !CanAppend(30, 30), "edges of the bound");

    // Appending after a removal frees a place again (the game swaps the last record in and counts down).
    List churn(kCapacity, true);
    for (uint32_t i = 0; i < kCapacity; ++i) churn.Append();
    --churn.count;
    Check(churn.Append() && !churn.Append(), "a freed place can be taken once");

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

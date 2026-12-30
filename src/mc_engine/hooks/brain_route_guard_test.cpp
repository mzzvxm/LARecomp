// The rule of brain_route_guard.h, without the game. Exit 0 = passed.

#include <cstdio>
#include <map>

#include "brain_route_guard.h"

namespace {

namespace brain_route = mcla::hooks::brain_route;

struct Mem {
    std::map<uint32_t, uint32_t> words;
    uint32_t Read32(uint32_t address) const {
        const auto it = words.find(address);
        return it == words.end() ? 0 : it->second;
    }
    void Write32(uint32_t address, uint32_t value) { words[address] = value; }
};

int g_failed = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    ++g_failed;
    std::printf("FAIL: %s\n", what);
}

constexpr uint32_t kBrain = 0x40001000;
constexpr uint32_t kRouteObject = 0x40002000;

Mem Following(uint32_t route) {
    Mem mem;
    mem.words[kBrain + brain_route::kState] = brain_route::kFollowing;
    mem.words[kBrain + brain_route::kRoute] = route;
    return mem;
}

// What the game's handler does when the route ends, there is another destination and no lane is found: the route is
// forgotten and the state is left as it was.
void GameEndsRouteWithNoLane(Mem& mem) { mem.words[kBrain + brain_route::kRoute] = 0; }

}  // namespace

int main() {
    {
        Mem mem = Following(kRouteObject);
        GameEndsRouteWithNoLane(mem);
        Check(brain_route::Repair(mem, kBrain), "a driver following no route is repaired");
        const bool update_reads_the_route = mem.Read32(kBrain + brain_route::kState) == brain_route::kFollowing;
        Check(!update_reads_the_route, "the next update does not read the missing route");
        Check(mem.Read32(kBrain + brain_route::kState) == brain_route::kNoLane, "the driver has no lane");
        Check(!brain_route::Repair(mem, kBrain), "it is repaired once");
    }
    {
        Mem mem = Following(kRouteObject);
        const Mem before = mem;
        Check(!brain_route::Repair(mem, kBrain) && mem.words == before.words, "a driver with its route is left alone");
    }
    for (uint32_t state = 0; state <= 6; ++state) {
        if (state == brain_route::kFollowing) continue;
        Mem mem = Following(0);
        mem.words[kBrain + brain_route::kState] = state;
        const Mem before = mem;
        Check(!brain_route::Repair(mem, kBrain) && mem.words == before.words, "a driver in another state is left alone");
    }
    if (g_failed == 0) std::printf("brain_route_guard: passed\n");
    return g_failed == 0 ? 0 : 1;
}

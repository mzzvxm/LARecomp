// Check of state_watch.h. Exit 0 = passed.
#include <bit>
#include <cstdio>
#include <cstring>
#include <map>

#include "state_watch.h"

namespace {
int failures = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}
}  // namespace

int main() {
    using mc::state_watch::Change;
    using mc::state_watch::GuestText;

    uint8_t memory[64] = {};
    std::memcpy(memory + 8, "Array overrun", 14);
    std::memcpy(memory + 32, "a\nb\x01", 5);
    Check(GuestText(memory, 8) == "Array overrun", "a string is read to its end");
    Check(GuestText(memory, 8, 5) == "Array", "a long string is cut");
    Check(GuestText(memory, 32) == "a?b?", "control characters cannot break the log line");
    Check(GuestText(memory, 0).empty(), "address 0 is not read");

    Change flag(false);
    Check(!flag.To(false), "the starting value is not news");
    Check(flag.To(true), "a change is news");
    Check(!flag.To(true), "the same value again is not");
    Check(flag.To(false), "the change back is");

    // A car manager with one car in slot 0 of each list, in a fake memory.
    using mc::state_watch::LocalCarDamagedOut;
    std::map<uint32_t, uint32_t> words;
    const auto read = [&words](uint32_t a) { return words.count(a) ? words[a] : 0u; };
    const auto damage = [&words](float current) { words[0x40003024] = std::bit_cast<uint32_t>(current); };
    Check(!LocalCarDamagedOut(read, false), "no manager, no answer");
    words[0x82874374] = 0x40000000;
    Check(!LocalCarDamagedOut(read, false), "an empty list, no answer");
    words[0x40000084] = 1;           // main list count
    words[0x40000008] = 0x40001000;  // main list, slot 0
    words[0x40001030] = 0x40002000;  // car -> instance
    words[0x40002014] = 0x40003000;  // instance -> damage
    words[0x40003008] = 0x40004000;  // damage -> limits
    words[0x40004018] = std::bit_cast<uint32_t>(100.0f);
    damage(99.0f);
    Check(LocalCarDamagedOut(read, false) == false, "under the limit the car runs");
    damage(100.0f);
    Check(LocalCarDamagedOut(read, false) == true, "at the limit it is damaged out");
    Check(!LocalCarDamagedOut(read, true), "the other list is its own");
    words[0x40000104] = 1;
    words[0x40000088] = 0x40001000;
    Check(LocalCarDamagedOut(read, true) == true, "slot 0 of the other list");
    words[0x40004018] = 0;
    Check(!LocalCarDamagedOut(read, false), "a car with no limit says nothing");
    words[0x40002014] = 0;
    Check(!LocalCarDamagedOut(read, false), "a car with no damage object says nothing");

    // Repairs. A car with no damage data, or no car at all, reads as nothing.
    using mc::state_watch::LocalCar;
    using mc::state_watch::ReadCarDamage;
    Check(!ReadCarDamage(read, 0), "a null car has no damage to read");
    Check(!ReadCarDamage(read, 0x40001000), "a car with no damage object has none either");
    Check(LocalCar(read, false) == 0x40001000, "the local car is slot 0");
    words[0x40000084] = 0;
    Check(LocalCar(read, false) == 0, "no local car in an empty list");
    words[0x40000084] = 1;
    words[0x40002014] = 0x40003000;
    words[0x40004018] = std::bit_cast<uint32_t>(350.0f);
    damage(62.0f);
    Check(ReadCarDamage(read, 0x40001000)->current == 62.0f, "the damage is read");

    using mc::state_watch::RepairBy;
    using mc::state_watch::RepairLog;
    RepairLog log;
    Check(!log.Poll(1, 50.0f, 0), "nothing to say before a repair");
    Check(log.Repaired(RepairBy::kRaceMenu, 1, 62.0f, 0.0f, 1000) ==
              "asked by a race menu: damage 62.0 before, 0.0 after",
          "a repair gives one line");
    Check(!log.Poll(1, 0.0f, 1100), "a car that stays repaired is not news");
    Check(!log.Poll(1, 0.4f, 1200), "a scratch under the margin is not news");
    Check(!log.Poll(0, std::nullopt, 1300), "no car for a while does not end the watch");
    Check(log.Poll(1, 62.0f, 3500) == "damage is up again: 62.0, 2.5 s after the repair",
          "damage that comes back is logged with the time");
    Check(!log.Poll(1, 80.0f, 3600), "once only");

    log.Repaired(RepairBy::kMenuScript, 1, 10.0f, 0.0f, 0);
    Check(log.Poll(2, 30.0f, 100) == "damage is up again: 30.0, 0.1 s after the repair (another car object)",
          "a different car object is said so");
    log.Repaired(RepairBy::kGameCode, 1, 10.0f, 0.0f, 0);
    Check(!log.Poll(1, 62.0f, RepairLog::kWatchMs + 1), "a crash long after is not the repair's business");
    Check(!log.Watching(), "the watch ends");

    Check(log.Repaired(RepairBy::kRaceMenuQuick, 1, 62.0f, 0.0f, 0) ==
              "asked by a race menu (quick repair): damage 62.0 before, 0.0 after",
          "the quick repair says it is one");
    Check(log.Repaired(RepairBy::kJoiningOnline, 0, std::nullopt, std::nullopt, 0) ==
              "asked by joining an online game: damage unknown before, unknown after",
          "a repair with no readable car is still logged");
    Check(!log.Watching(), "and there is nothing to watch");
    Check(log.Repaired(RepairBy::kRaceMenu, 1, 62.0f, 62.0f, 0) ==
              "asked by a race menu: damage 62.0 before, 62.0 after",
          "a repair that did nothing shows as such");
    Check(!log.Poll(1, 62.0f, 100), "unchanged damage is not damage come back");

    if (failures == 0) std::printf("state_watch: passed\n");
    return failures != 0;
}

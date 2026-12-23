#pragma once
//
// Players the game shows by a number that is not their identity's XUID: a Rate My
// Ride record carries its owner's key, and a leaderboard row a number made from it.
// Both come with a gamertag. The GAMER CARD gets only the number, so the name that
// went with it is kept here. Any thread; nothing is written to disk.
//

#include <cstdint>
#include <string>

namespace larecomp::online {

struct KnownPlayer {
    std::string name;
    uint32_t ratings = 0;  // of the ride seen last; 0 = none seen, or not rated yet
    float average = 0.0f;
};

void RememberPlayer(uint64_t number, const std::string& name);
void RememberRide(uint64_t number, const std::string& name, uint32_t ratings, float average);

bool FindKnownPlayer(uint64_t number, KnownPlayer& out);

}  // namespace larecomp::online

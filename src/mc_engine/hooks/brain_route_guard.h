#pragma once
// ===========================================================================
// A cruising driver must not be left following a route it no longer has (brain_route_guard.cpp).
// Pure: no guest, no SDK; brain_route_guard_test.cpp checks it.
// ===========================================================================
// The driver of a car heading for destinations (BrainCruising) keeps the route it follows while it is in the "following"
// state. When the route reports its end and there is another destination, the game's handler (sub_82745DC8) drops the
// route and looks for a lane by the car to drive on from. Where it finds none, it returns with the state still
// "following". The next update (sub_82746340) then reads the missing route and the game closes.
//
// The driver is put in the game's own "no lane" state instead, the one it gets when a route search fails. The update
// handles that state by placing the car on a lane at its destination, and tries again on later updates.
// ===========================================================================

#include <cstdint>

namespace mcla::hooks::brain_route {

inline constexpr uint32_t kRoute = 1648;
inline constexpr uint32_t kState = 1708;
inline constexpr uint32_t kFollowing = 5;
inline constexpr uint32_t kNoLane = 4;

// `Mem` answers Read32(address) and Write32(address, value), big-endian. Returns whether the driver had to be repaired.
template <typename Mem>
bool Repair(Mem& mem, uint32_t brain) {
  if (mem.Read32(brain + kState) != kFollowing || mem.Read32(brain + kRoute) != 0) return false;
  mem.Write32(brain + kState, kNoLane);
  return true;
}

}  // namespace mcla::hooks::brain_route

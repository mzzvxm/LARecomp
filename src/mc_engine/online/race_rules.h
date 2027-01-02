#pragma once
// The rules of an online race (race_rules.cpp).
#include <cstdint>

#include "race_rules_core.h"

namespace larecomp::race_rules {

// Around the game's step of a car's controls, gears and engine (mcVehicleControlTick, input/steering_trace.cpp).
void BeforeCarStep(uint32_t sim);
void AfterCarStep();

// The rules of the room the player is in. Any thread.
Rules RoomRules();

}  // namespace larecomp::race_rules

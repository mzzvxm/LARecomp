#pragma once
// The rules of an online race (race_rules.cpp).
#include <cstdint>

namespace larecomp::race_rules {

// Around the game's step of a car's controls, gears and engine (mcVehicleControlTick, input/steering_trace.cpp).
void BeforeCarStep(uint32_t sim);
void AfterCarStep();

}  // namespace larecomp::race_rules

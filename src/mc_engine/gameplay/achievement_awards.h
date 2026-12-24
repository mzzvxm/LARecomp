#pragma once

#include <cstdint>

namespace larecomp::achievement_awards {

// Looks at the game's list of earned awards now and then, and unlocks the achievements it says are earned that the
// achievement file lacks (achievement_awards_core.h). With the debug setting mcla_test_achievement set it also logs the list.
// `awards` is the guest address of the object that holds the list. On the guest main thread.
void Update(uint32_t awards);

}  // namespace larecomp::achievement_awards

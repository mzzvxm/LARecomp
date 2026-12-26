#pragma once
// Draws the traffic cars where they are at this frame's time, see traffic_step.cpp.

#include <cstdint>

namespace mc::traffic_step {

// Render thread, at the entry of the traffic's item draw: remembers which item draws which car.
void NoteItem(uint32_t item);
// Update thread, after the game handed the finished update to the render thread.
void OnHandOver(uint8_t* base);

}  // namespace mc::traffic_step

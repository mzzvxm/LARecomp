#pragma once
// DEBUG ONLY (mcla_traffic_trace): per frame positions of the nearest traffic cars, see traffic_trace.cpp.

#include <cstdint>

namespace mc::traffic_trace {

// Update thread, after the game handed the finished update to the render thread.
void OnHandOver(const uint8_t* base, uint32_t r13);
// Render thread, at the entry of the traffic's item draw (r3 = the item).
void NoteItem(uint32_t item);
// Render thread, where the item's body draw sets its World matrix.
void NoteWorld(const uint8_t* base, uint32_t item);
// Render thread, at the entry of the model skinning step (r3 = the model object).
void NoteBodyTransform(uint32_t object);
// Update thread, before a game update is planned: mcla_traffic_trace_jitter_ms.
void Jitter();

}  // namespace mc::traffic_trace

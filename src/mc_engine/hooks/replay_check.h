#pragma once
//
// What a replay has to repeat that its recorded controls and steps do not hold (hooks/replay_check.cpp).
// The game's update thread only.
//
namespace mc::replay_check {

// An unrecognised recording retains the original handling.
bool CorrectedHandling();

// The car's steering took the keyboard's quick rate in the update being recorded.
void NoteQuickSteer();

// True while a replay is in an update of this session's race that took the quick rate.
bool ReplayedQuickSteer();

// True once after the game started recording a race or playing a replay.
bool TakeStart();

}  // namespace mc::replay_check

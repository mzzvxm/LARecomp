#pragma once
//
// The keyboard's lean in the air. The game reads the left stick's up and down in the air only while weight
// transfer is held, so a controller leans with that button and the stick, and the keyboard with its weight
// transfer key and the throttle or brake key.
//

namespace larecomp::slip {

// Off the ground: at least two of the car's wheels were updated a moment ago, and none of them touches.
inline bool AirborneFrom(int fresh_wheels, int grounded_wheels) { return fresh_wheels >= 2 && grounded_wheels == 0; }

// +1: the stick forward (the throttle key), -1: back (the brake key), 0: left alone. Nothing on the ground,
// where the same keys steer no weight.
inline int AirLean(bool airborne, bool weight, bool forward, bool back) { return airborne && weight ? int(forward) - int(back) : 0; }

}  // namespace larecomp::slip

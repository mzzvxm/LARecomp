#pragma once
//
// The roof the player's own Cobra or Murcielago Roadster kept from online
// (own_hardtop.cpp).
//

namespace larecomp::own_hardtop {

// After the save is read into the garage (sub_822D2258): takes the roof off
// every car of the player's that has one.
void AfterSaveLoad(unsigned char* base);

}  // namespace larecomp::own_hardtop

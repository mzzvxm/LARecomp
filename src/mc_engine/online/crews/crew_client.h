#pragma once
//
// Keeps the website's crew list while this player is in an online room.
//

#include <memory>

#include "crew_list.h"

namespace larecomp::crew {

// Every frame, on the game thread: asks the website when the list is due.
void ClientTick();

// The list to draw from, never null; empty outside an online room, where nobody checks
// that a name is its player's. Any thread. The same pointer until it changes.
std::shared_ptr<const List> Current();

}  // namespace larecomp::crew

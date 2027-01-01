#pragma once
//
// The car physics files (.xct) a server's own mods bring, for the online rules (stock_physics.cpp): in a room of that server a
// car of one of its mods runs on them instead of on the game's.
//
// The values come from the server, never from the disk: the files are read again over HTTP and stay in memory, so a player who
// edits the mod they downloaded drives with the server's copy all the same. The hash in the server's list is no proof of a
// local file (anyone can make a file for an FNV-1a hash), which is why none is asked for.
//

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "stock_physics_rules.h"

namespace larecomp::server_tunes {

struct Tune {
    std::string mod;            // the server's mod it is from
    std::vector<uint8_t> data;  // unpacked, as stock_physics::FileImage reads it
    stock_physics::Samples rating;  // from the same mod's sample lists; not complete when it has none for the car
};
using Tunes = std::map<std::string, Tune>;  // by car, lower case

// Game thread, once a frame: notices the server and the room changing, and asks for the files again on a thread of its own.
void Tick();

// What the server the game is on allows for the cars installed here. Never null; the same object until something changes.
std::shared_ptr<const Tunes> Current();

// Whether the server has been asked once, or there is none to ask.
bool Settled();

}  // namespace larecomp::server_tunes

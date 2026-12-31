#pragma once
//
// The other players of the session, as the game's own table of remote gamers has them (remote_players.cpp).
//

#include <cstdint>
#include <string>
#include <vector>

namespace larecomp::online {

// How many others are in the session, as of the game's last net update; only of use while a session is up. Any thread.
int RemotePlayers();

// The gamertag of the player a received car description belongs to; empty when it is nobody's in the table. `description`
// is what sub_8229B4F0 reads the car from. Game thread, inside the net update.
std::string PlayerOfCar(uint32_t description);

struct RemotePlayer {
    uint32_t vip = 0;  // the relay's address for them
    std::string tag;
};
// The others in the session, as of the last net update. Any thread.
std::vector<RemotePlayer> RemoteList();

}  // namespace larecomp::online

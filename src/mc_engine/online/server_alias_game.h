// The game's side of server_alias.h: the look-up at start and the online client's server setting.
#pragma once

namespace larecomp::server_alias {

// Call once, before the title starts: gives the online client's setting its numeric address, keeps it
// numeric when the player picks a server, and starts the look-up of the official name. Waits for nothing.
void StartForGame();

}  // namespace larecomp::server_alias

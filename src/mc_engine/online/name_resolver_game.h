#pragma once

#include <string>

#include "server_names.h"

namespace larecomp::online {

// Has the online client take server names from a lookup on another thread. Called once, when the game starts.
void StartNameResolver();

// Whether a switch or a change of server may go ahead for "host" or "host:port". Never waits.
ServerNames::Step CheckServerName(const std::string& server);

// Nothing is waiting for a name any more.
void EndServerNameWait();

// Whether the online client was last given this server's address.
bool ClientIsOn(const std::string& server);

}  // namespace larecomp::online

#pragma once
// The online version this game speaks now, and the limits that go with it. online_speak.h has the rule.
#include <string>

#include "online_version.h"

namespace larecomp::online {

// Only a relay requiring the current version can run votes.
bool VotesEnabled();

// Asks for the range of the server setting `server` ("host" or "host:port") and makes the choice from it. False
// while the server is being asked: call again. Never waits.
bool ChooseVersion(const std::string& server);

// The same with a range the caller has in hand.
void ChooseVersion(const std::string& host, uint16_t port, const online_version::Range& range);

// Online was switched off.
void ForgetVersion();

// Hands the version to the online client; once at startup, before it first connects.
void StartVersion();

}  // namespace larecomp::online

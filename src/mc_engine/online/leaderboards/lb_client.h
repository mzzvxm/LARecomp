#pragma once
//
// Game-side leaderboard backend.
//
// Requests follow Rate My Ride's destination (rmr::client::ChooseTarget).
// A worker handles them so the game never waits on the network. Only a
// community server can fall back to the local leaderboard store (HTTP 404
// on /lb/v1). A linked request never falls back under another identity.
//

#include <cstdint>
#include <functional>
#include <string>

#include "lb_protocol.h"

namespace lb {
class Store;
}

namespace lb::client {

bool Enabled();
bool Diag();

// The current player's owner key (the same identity Rate My Ride uses).
uint64_t PlayerOwnerKey();

std::string DescribeTarget();

using Done = std::function<void(Response&&)>;

// The token is filled in here. `done` runs on the worker thread.
void Submit(Request&& req, Done done);

// The local store (opened on first use), for the Online Tournament prizes the
// local Rate My Ride store settles from these leaderboards. Null if unusable.
Store* LocalStoreForAwards();

}  // namespace lb::client

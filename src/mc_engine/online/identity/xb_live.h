#pragma once

#include <chrono>

#include "../rate_my_ride/rmr_net.h"

namespace larecomp::xb {

struct Status {
    bool pending = false;
    bool session_expired = false;  // one UI tick, also while F8 is closed
    std::string code;
    std::string gamertag;
    std::string message;
};

// F8 owns the sign-in flow. Closing the window does not interrupt approval on another device.
bool Available();

// The SDK's relay switch controls Windows. Other platforms have a session-only
// Online switch for scores and rides, independent of the unavailable relay.
bool ScoresOnline();
void SetScoresOnline(bool online);
bool Enabled();

Status Update(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
void Start();
void SignOut();

// Game workers see the account ID but never the website login or the session token.
uint64_t Xuid();
rmr::net::PostResult Post(uint64_t xuid, const char* path, const std::vector<uint8_t>& body, bool score = false);

}  // namespace larecomp::xb

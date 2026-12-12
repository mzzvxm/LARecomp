#pragma once
//
// Game-side Rate My Ride backend.
//
// Picks where requests go (re-evaluated per request, so toggling online at
// runtime applies to the next one):
//   online off / "local"     -> local store
//   rmr_server set           -> that server ("host[:port]")
//   signed in through F8     -> authenticated HTTPS to 360.xb.live
//   mcla_online_enable on     -> the relay host (mcla_online_server) on
//                                rmr_server_port, i.e. the shared server
//   otherwise                 -> a local store in <user data>/ratemyride, which
//                                every profile on this machine shares
// Requests run on one background thread so the game never waits on the
// network; the caller gets the response back on that thread.
//

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "../identity/xb_live.h"
#include "rmr_net.h"
#include "rmr_protocol.h"

namespace rmr::client {

bool Enabled();
bool Diag();

// The current player's secret token and the public owner key derived from it.
// Kept with the online identity (../identity/identity_store.h), outside the
// save folder; an old <user data>/<profile>/ratemyride/identity.key is moved
// there on first use.
Token PlayerToken();
uint64_t PlayerOwnerKey();

enum class Backend { kLocal, kCommunity, kXbLive };

struct Target {
  Backend backend = Backend::kLocal;
  std::string host;
  uint16_t port = 0;
  uint64_t linked_xuid = 0;

  bool operator==(const Target&) const = default;

  // Replace even a pre-filled token. Linked requests authenticate only via HTTPS.
  void SetRequestToken(Token& token) const {
    token = backend == Backend::kXbLive ? Token{} : PlayerToken();
  }

  bool UsesLinkedAccount() const { return backend == Backend::kXbLive && linked_xuid != 0; }
  int Attempts(bool write) const { return backend == Backend::kCommunity && write ? 3 : 1; }
};

inline Target ChooseTarget(bool online, const std::string& server, const std::string& relay,
                           int configured_port, uint64_t linked_xuid) {
  if (!online || server == "local") return {};
  if (server.empty() && linked_xuid) return {Backend::kXbLive, "360.xb.live", 443, linked_xuid};
  Target t;
  t.port = configured_port > 0 && configured_port <= 65535 ? uint16_t(configured_port) : kDefaultPort;
  uint16_t relay_port = 0;
  if (server.empty()) net::SplitHostPort(relay, t.host, relay_port);
  else net::SplitHostPort(server, t.host, t.port);
  if (!t.host.empty()) t.backend = Backend::kCommunity;
  return t;
}

Target ResolveTarget();
inline net::PostResult Post(const Target& target, const char* path, const std::vector<uint8_t>& body, bool score = false) {
  // A queue can outlive a sign-in or a server change. Never send that job as another player.
  if (target.backend == Backend::kLocal || target != ResolveTarget()) return {.error = "Online destination changed"};
  if (target.backend == Backend::kXbLive) return larecomp::xb::Post(target.linked_xuid, path, body, score);
  return net::Post(target.host, target.port, path, body, net::kConnectTimeoutMs, net::kIoTimeoutMs);
}

// The user data root (the directory the profiles live in).
std::filesystem::path UserDataRoot();

// Human-readable destination of the next request ("local <dir>" / "host:port").
std::string DescribeTarget();

using Done = std::function<void(Response&&)>;
void Submit(Request&& req, Done done);

}  // namespace rmr::client

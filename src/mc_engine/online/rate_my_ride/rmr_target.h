#pragma once

#include "../server_alias.h"
#include "rmr_net.h"
#include "rmr_protocol.h"

namespace rmr::client {

struct Target {
  bool remote = false;
  std::string host;
  uint16_t port = 0;
};

inline Target ResolveTargetRule(const std::string& server, int configured_port, bool online,
                                const std::string& relay) {
  Target target;
  if (!online || server == "local") return target;
  uint16_t port = configured_port > 0 && configured_port < 65536
                      ? static_cast<uint16_t>(configured_port) : kDefaultPort;
  if (!server.empty()) {
    net::SplitHostPort(server, target.host, port);
  } else {
    uint16_t relay_port = 0;
    net::SplitHostPort(relay, target.host, relay_port);
  }
  target.host = larecomp::server_alias::ShownHost(target.host);
  target.remote = !target.host.empty();
  target.port = port;
  return target;
}
}  // namespace rmr::client

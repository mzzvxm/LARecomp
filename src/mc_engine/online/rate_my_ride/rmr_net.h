#pragma once
//
// Minimal HTTP/1.1 over plain sockets for Rate My Ride: one POST per
// connection, Content-Length bodies, no TLS, no keep-alive. Enough for the
// game's few small requests, and plain HTTP keeps the server reachable from a
// browser or curl (GET /rmr/v1 reports its status) and ready for a web front
// end later.
//

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "rmr_protocol.h"

namespace rmr::net {

// The game's own timeouts for one request to the Rate My Ride / leaderboards server (rmr_client.cpp and lb_client.cpp use
// them; larecomp_online_tool asks with the same).
inline constexpr int kConnectTimeoutMs = 3000;
inline constexpr int kIoTimeoutMs = 15000;
// Request line and headers share one deadline; the body gets a per-read idle
// timeout and a total cap that fits a legal ride upload on a slow uplink.
inline constexpr int kServerReadTimeoutMs = 10000;
inline constexpr int kServerBodyIdleTimeoutMs = 10000;
inline constexpr int kServerBodyTotalTimeoutMs = 120000;
inline constexpr size_t kServerPerIp = 4;
inline constexpr size_t kServerBodyBudgetBytes = 64 * 1024 * 1024;
// Open connections the server holds (waiting for a header, queued or served).
// The pool is 14 threads whatever this is; a waiting connection costs a socket
// and at most 16 KB of header buffer, so 768 is at most ~12 MB. The cap sits
// below 1024 because the pool waits on a socket with select(), which refuses a
// descriptor numbered FD_SETSIZE or more (systemd's default soft limit on open
// files is also 1024).
inline constexpr size_t kServerMaxConnections = 768;
// Connections the kernel queues for accept() before it drops new ones: a
// restart that brings every client back at once fits.
inline constexpr int kServerListenBacklog = 128;
// Request body limits for the server routes, checked from headers before the
// body is read. Other routes fall back to the server's overall cap.
inline constexpr size_t kSmallRouteBodyBytes = 256;
inline constexpr size_t kMasterIdentityBodyBytes = 4096;
inline constexpr size_t kLeaderboardBodyBytes = 4096;
// One packed decal picture and its header (decals/decal_protocol.h).
inline constexpr size_t kDecalBodyBytes = 264 * 1024;

using RouteBodyLimit = std::function<size_t(const std::string& method, const std::string& path)>;

// Body limit for one request, chosen from its method and path (without query).
// Returns the largest size_t when the route has no smaller limit.
size_t DefaultRouteBodyLimit(const std::string& method, const std::string& path);

struct PostResult {
  bool transport_ok = false;  // connected, sent, and got a complete response
  bool sent = false;          // the whole request went out, so the server may have run it
  bool timed_out = false;
  int status = 0;             // HTTP status code
  std::vector<uint8_t> body;
  std::string error;          // human-readable transport failure
};

// Splits "host[:port]"; keeps `port` when none is given.
void SplitHostPort(const std::string& in, std::string& host, uint16_t& port);

PostResult Post(const std::string& host, uint16_t port, const std::string& path,
                const std::vector<uint8_t>& body, int connect_timeout_ms, int io_timeout_ms);

struct HttpRequest {
  std::string method;
  std::string path;
  std::string peer;  // "a.b.c.d:port"
  std::vector<std::pair<std::string, std::string>> headers;  // name, trimmed value
  std::vector<uint8_t> body;
};

struct HttpResponse {
  int status = 200;
  std::string content_type = "application/octet-stream";
  std::vector<uint8_t> body;
};

using Handler = std::function<void(const HttpRequest&, HttpResponse&)>;

// Serves until `stop` turns true (checked about once a second). Connections are
// handled by a bounded pool with per-IP connection limits. Returns false when the port cannot be bound.
// `bind_ipv4` is the local IPv4 address to listen on as a number (127.0.0.1 =
// 0x7F000001, BindAddress::host_order); 0 (the default) is every interface.
// 127.0.0.1 keeps the server on this machine (the --bind option of the
// servers, ../bind_address.h).
bool Serve(uint16_t port, const Handler& handler, const std::atomic<bool>& stop,
           std::string* error, uint32_t bind_ipv4 = 0, size_t per_ip = kServerPerIp,
           int read_timeout_ms = kServerReadTimeoutMs,
           size_t max_body_bytes = rmr::kMaxRequestBytes,
           size_t body_budget_bytes = kServerBodyBudgetBytes,
           RouteBodyLimit route_body_limit = DefaultRouteBodyLimit,
           size_t max_connections = kServerMaxConnections);

// Serves on an already-bound, listening TCP socket (a native socket handle
// passed as intptr_t) instead of creating and binding one. Takes ownership
// and closes it. Used for systemd socket activation (../socket_activation.h).
bool ServeOnSocket(std::intptr_t listener, const Handler& handler,
                   const std::atomic<bool>& stop, std::string* error,
                   size_t per_ip = kServerPerIp, int read_timeout_ms = kServerReadTimeoutMs,
                   size_t max_body_bytes = rmr::kMaxRequestBytes,
                   size_t body_budget_bytes = kServerBodyBudgetBytes,
                   RouteBodyLimit route_body_limit = DefaultRouteBodyLimit,
                   size_t max_connections = kServerMaxConnections);

}  // namespace rmr::net

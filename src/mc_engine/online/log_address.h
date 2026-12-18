#pragma once

#include <cstdio>
#include <string>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

namespace larecomp::online {

// Addresses used for routing and dashboard state must remain unmodified.
inline std::string LogAddress(const std::string& address, bool full) {
  if (full) return address;
  std::string host = address;
  if (!host.empty() && host.front() == '[') {
    const size_t end = host.find(']');
    if (end == std::string::npos) return "[invalid address]";
    host = host.substr(1, end - 1);
  }
  in6_addr v6{};
  if (inet_pton(AF_INET6, host.c_str(), &v6) == 1) {
    const auto* b = reinterpret_cast<const unsigned char*>(&v6);
    char out[32];
    std::snprintf(out, sizeof(out), "%x:%x:%x::x", (unsigned(b[0]) << 8) | b[1],
                  (unsigned(b[2]) << 8) | b[3], (unsigned(b[4]) << 8) | b[5]);
    return out;
  }
  const size_t colon = host.find(':');
  if (colon != std::string::npos) host.resize(colon);
  in_addr v4{};
  if (inet_pton(AF_INET, host.c_str(), &v4) == 1) {
    const auto* b = reinterpret_cast<const unsigned char*>(&v4);
    return std::to_string(b[0]) + "." + std::to_string(b[1]) + "." +
           std::to_string(b[2]) + ".x";
  }
  return "[address hidden]";
}

}  // namespace larecomp::online

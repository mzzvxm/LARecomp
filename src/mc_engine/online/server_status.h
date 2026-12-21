#pragma once
//
// Small helpers shared by the standalone servers' HTTP /status endpoint:
// process id, loopback peer test and JSON string escaping.
//

#include <cstdint>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace larecomp::online {

inline long CurrentProcessId() {
#if defined(_WIN32)
  return static_cast<long>(_getpid());
#else
  return static_cast<long>(getpid());
#endif
}

// Dotted decimal IPv4 address only.
inline bool ParseIpv4(std::string_view text, uint32_t* out) {
  uint32_t value = 0;
  int parts = 0;
  size_t i = 0;
  while (i <= text.size()) {
    size_t j = i;
    uint32_t n = 0;
    while (j < text.size() && text[j] >= '0' && text[j] <= '9') {
      n = n * 10 + static_cast<uint32_t>(text[j] - '0');
      if (++j - i > 3) return false;
    }
    const size_t digits = j - i;
    if (digits == 0 || n > 255) return false;
    value = (value << 8) | n;
    ++parts;
    if (j == text.size()) break;
    if (text[j] != '.' || parts == 4) return false;
    i = j + 1;
  }
  if (parts != 4) return false;
  if (out) *out = value;
  return true;
}

// HttpRequest::peer is "a.b.c.d:port" (the servers listen on IPv4 only).
inline bool IsLoopbackPeer(std::string_view peer) {
  const size_t colon = peer.rfind(':');
  std::string_view host = colon == std::string_view::npos ? peer : peer.substr(0, colon);
  if (host == "::1" || host == "[::1]") return true;
  uint32_t address = 0;
  if (!ParseIpv4(host, &address)) return false;
  return (address >> 24) == 127;
}

// The daily-limit key for an HTTP peer. A well-formed IPv4 address (with or
// without a numeric port) is reduced to its address, and a bracketed IPv6
// host with a numeric port after the closing bracket is reduced to that
// bracketed host. Other non-IPv4 text (for example an unbracketed IPv6
// literal or malformed peer) keeps the complete text and is never cut at a
// colon.
inline std::string PeerAddressKey(std::string_view peer) {
  uint32_t address = 0;
  if (ParseIpv4(peer, &address)) return std::string(peer);
  const size_t colon = peer.rfind(':');
  if (colon != std::string_view::npos && colon > 0 && colon + 1 < peer.size()) {
    const std::string_view host = peer.substr(0, colon);
    const std::string_view port = peer.substr(colon + 1);
    bool numeric = port.size() <= 5;
    uint32_t port_value = 0;
    for (char c : port) {
      if (c < '0' || c > '9') {
        numeric = false;
        break;
      }
      port_value = port_value * 10 + static_cast<uint32_t>(c - '0');
    }
    if (numeric && port_value <= 65535) {
      if (ParseIpv4(host, &address)) return std::string(host);
      if (host.size() >= 3 && host.front() == '[' && host.back() == ']' &&
          host.substr(1, host.size() - 2).find(':') != std::string_view::npos)
        return std::string(host);
    }
  }
  return std::string(peer);
}

// Length-independent byte comparison for secrets.
inline bool ConstantTimeEqual(std::string_view a, std::string_view b) {
  const size_t n = a.size() > b.size() ? a.size() : b.size();
  volatile size_t diff = a.size() ^ b.size();
  for (size_t i = 0; i < n; ++i) {
    const unsigned char ca = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
    const unsigned char cb = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
    diff = diff | static_cast<size_t>(ca ^ cb);
  }
  return diff == 0;
}

inline std::string JsonEscape(std::string_view text) {
  static const char* kHex = "0123456789abcdef";
  std::string out;
  for (const char ch : text) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\b') out += "\\b";
    else if (c == '\f') out += "\\f";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c < 0x20) {
      out += "\\u00";
      out += kHex[c >> 4];
      out += kHex[c & 15];
    } else {
      out += static_cast<char>(c);
    }
  }
  return out;
}

inline std::string JsonString(std::string_view text) {
  return "\"" + JsonEscape(text) + "\"";
}

}  // namespace larecomp::online

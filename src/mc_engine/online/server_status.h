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

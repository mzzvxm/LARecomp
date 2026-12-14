#pragma once
//
// Availability of the original SDK community relay. xb.live builds use
// RexLiveless sockets on all platforms and never start this relay client.
namespace larecomp {

#if defined(_WIN32)
inline constexpr bool kOnlineAvailable = true;
#else
inline constexpr bool kOnlineAvailable = false;
#endif

// The sentence every place uses (no full stop: a caller adds its own).
inline constexpr const char* kOnlineUnavailableText = "Online play is not available on Linux yet";

}  // namespace larecomp

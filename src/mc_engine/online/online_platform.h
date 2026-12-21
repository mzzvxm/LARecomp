#pragma once

// Whether this build can play online at all. The relay client is the SDK's and
// runs on Windows, Linux and macOS; the constant stays for a future system
// without one.
namespace larecomp {

inline constexpr bool kOnlineAvailable = true;

}  // namespace larecomp

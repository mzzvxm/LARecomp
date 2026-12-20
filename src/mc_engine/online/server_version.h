#pragma once
//
// The version string compiled into the standalone servers. Builds pass
// -DLARECOMP_SERVER_VERSION=<value> (for example the git commit); when the
// define is absent the servers report "unknown".
//

#ifndef LARECOMP_SERVER_VERSION
#define LARECOMP_SERVER_VERSION "unknown"
#endif

namespace larecomp::online {

inline constexpr const char* kServerVersion = LARECOMP_SERVER_VERSION;

}  // namespace larecomp::online

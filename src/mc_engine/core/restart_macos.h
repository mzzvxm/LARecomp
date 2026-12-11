#pragma once
#include <string_view>

namespace mcla::restart {
// Until the Mac has a verified process-identity handoff, reject all handoff
// arguments instead of starting beside the previous game.
inline bool MacNormalStart(int argc, const char* const* argv) {
  if (argc < 1 || !argv) return false;
  for (int i = 0; i < argc; ++i) {
    if (!argv[i]) return false;
    const std::string_view arg(argv[i]);
    if (arg == "--larecomp_restart_wait_pid" || arg.starts_with("--larecomp_restart_wait_pid="))
      return false;
  }
  return true;
}
}  // namespace mcla::restart

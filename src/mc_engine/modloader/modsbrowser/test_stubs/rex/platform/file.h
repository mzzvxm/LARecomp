#pragma once
// Stand-in for mod_download_test.cpp, which names its mod folder itself.
#include <filesystem>

namespace rex::platform {
inline std::filesystem::path GetExecutableFolder() { return std::filesystem::current_path(); }
}  // namespace rex::platform

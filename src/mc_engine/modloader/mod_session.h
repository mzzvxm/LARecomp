#pragma once

#include <cstddef>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace larecomp::mods {

// Each file-backed route makes its own decision using the same session switch.
enum class Route { kArchive, kTextures, kTextureDump, kModData, kMusic, kMaterials, kCityCache,
                   kStrings, kFonts, kKeycaps, kBrowser };

constexpr bool IsOneShot(bool value, bool command_line) { return value && command_line; }

// All files under a named mod folder belong to the same source.
inline std::string ModFolderOrigin(std::string_view folder) {
  return folder.empty() ? std::string{} : std::string("mod:") + std::string(folder);
}

// The set covers the whole process, including inputs accepted after startup.
// The callback runs under the lock so the log cannot reorder two updates.
class SessionCount {
 public:
  using Sink = std::function<void(size_t)>;
  SessionCount(bool disabled, Sink sink) : disabled_(disabled), sink_(std::move(sink)) { sink_(0); }

  void Accept(std::string_view source) {
    if (disabled_ || source.empty()) return;
    std::lock_guard lock(mutex_);
    if (sources_.emplace(source).second) sink_(sources_.size());
  }

 private:
  const bool disabled_;
  Sink sink_;
  std::mutex mutex_;
  std::set<std::string, std::less<>> sources_;
};

constexpr bool Enabled(Route route, bool without_mods) {
  switch (route) {
    case Route::kArchive: return !without_mods;
    case Route::kTextures: return !without_mods;
    case Route::kTextureDump: return !without_mods;
    case Route::kModData: return !without_mods;
    case Route::kMusic: return !without_mods;
    case Route::kMaterials: return !without_mods;
    case Route::kCityCache: return !without_mods;
    case Route::kStrings: return !without_mods;
    case Route::kFonts: return !without_mods;
    case Route::kKeycaps: return !without_mods;
    case Route::kBrowser: return !without_mods;
  }
  return false;
}

}  // namespace larecomp::mods

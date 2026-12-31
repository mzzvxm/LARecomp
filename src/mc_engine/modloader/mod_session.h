#pragma once

#include <array>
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

// All files under a named mod folder belong to the same source.
inline std::string ModFolderOrigin(std::string_view folder) {
  return folder.empty() ? std::string{} : std::string("mod:") + std::string(folder);
}

// The set covers the whole process, including inputs accepted after startup.
// The callback runs under the lock so the log cannot reorder two updates.
class SessionCount {
 public:
  using Sink = std::function<void(size_t)>;
  using WarningSink = std::function<void(std::string_view)>;
  SessionCount(bool disabled, Sink sink, bool defer_zero = false, WarningSink warning = {})
      : disabled_(disabled), sink_(std::move(sink)), warning_(std::move(warning)) {
    if (disabled_ || !defer_zero) { sink_(0); reported_ = true; }
  }

  void FinishScan() {
    std::lock_guard lock(mutex_);
    if (!reported_) { sink_(0); reported_ = true; }
  }

  void Accept(std::string_view source) {
    if (source.empty()) return;
    std::lock_guard lock(mutex_);
    if (!sources_.emplace(source).second) return;
    if (disabled_) {
      if (warning_) warning_(source);
    } else {
      sink_(sources_.size());
      reported_ = true;
    }
  }

  // Takes back a source that turned out not to fit and is not loaded.
  void Retract(std::string_view source) {
    std::lock_guard lock(mutex_);
    const auto it = sources_.find(source);
    if (it == sources_.end()) return;
    sources_.erase(it);
    if (!disabled_) sink_(sources_.size());
  }

 private:
  const bool disabled_;
  Sink sink_;
  WarningSink warning_;
  bool reported_ = false;
  std::mutex mutex_;
  std::set<std::string, std::less<>> sources_;
};

// Publish the sources the scan accepted before building or mounting an archive.
template <typename Entries, typename Accept>
void AcceptScannedMods(const Entries& entries, Accept accept) {
  for (const auto& entry : entries) accept(entry.mod_name);
}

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

// Report the effective session policy, not whether each loader was reached.
inline std::string RoutePolicy(bool without_mods) {
  constexpr std::array routes{
      std::pair{Route::kArchive, "archive"}, std::pair{Route::kTextures, "textures"},
      std::pair{Route::kTextureDump, "texture-dump"}, std::pair{Route::kModData, "mod-data"},
      std::pair{Route::kMusic, "music"}, std::pair{Route::kMaterials, "materials"},
      std::pair{Route::kCityCache, "city-cache"}, std::pair{Route::kStrings, "strings"},
      std::pair{Route::kFonts, "fonts"}, std::pair{Route::kKeycaps, "keycaps"},
      std::pair{Route::kBrowser, "browser"}};
  std::string result;
  for (const auto& [route, name] : routes) {
    if (!result.empty()) result += ' ';
    result += name;
    result += Enabled(route, without_mods) ? "=on" : "=off";
  }
  return result;
}

}  // namespace larecomp::mods

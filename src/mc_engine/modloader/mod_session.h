#pragma once

namespace larecomp::mods {

// Each file-backed route makes its own decision using the same session switch.
enum class Route { kArchive, kTextures, kTextureDump, kModData, kMusic, kMaterials, kCityCache,
                   kStrings, kFonts, kKeycaps, kBrowser };

constexpr bool IsOneShot(bool value, bool command_line) { return value && command_line; }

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

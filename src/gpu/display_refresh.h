#pragma once
// ===========================================================================
// MCLA GPU renderer -- the refresh rate of the display a window is on
// ===========================================================================
// Frame generation sizes its default frame rate cap from it (HALF DISPLAY).
//
// Windows: the current mode of the monitor the window is on (a variable refresh display reports its
//          highest rate).
// Linux:   the SDK's SDL3 window is the one Plume was given (native_window.h), so SDL's own answer for
//          the display it is on.
// Elsewhere, and whenever it cannot be told: 0.
// ===========================================================================

#include <cstdint>
#include <vector>
#include <cwchar>

#include <plume_render_interface.h>

#include "display_refresh_rules.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <plume_apple.h>
#elif defined(PLUME_SDL_VULKAN_ENABLED)
#include <SDL3/SDL_video.h>
#endif

namespace mcla::gpu {

inline DisplayRefreshSnapshot ReadDisplayRefreshSnapshot(plume::RenderWindow window) {
#if defined(_WIN32)
  const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  const uintptr_t identity = reinterpret_cast<uintptr_t>(monitor);
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (!monitor || !GetMonitorInfoW(monitor, &info)) return {identity, 0};
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  if (!EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) return {identity, 0};
  return {identity, mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 0u};
#elif defined(__APPLE__)
  const auto apple = plume::queryAppleDisplayRefreshRate(window.window);
  return {apple.displayId, apple.hz > 1 ? apple.hz : 0u};
#elif defined(PLUME_SDL_VULKAN_ENABLED)
  const SDL_DisplayID display = window ? SDL_GetDisplayForWindow(window) : 0;
  const SDL_DisplayMode* mode = display ? SDL_GetCurrentDisplayMode(display) : nullptr;
  return {static_cast<uintptr_t>(display), mode && mode->refresh_rate > 1.0f
                                               ? uint32_t(mode->refresh_rate + 0.5f) : 0};
#else
  (void)window;
  return {};
#endif
}

inline uint32_t ReadDisplayRefreshHz(plume::RenderWindow window) {
  return ReadDisplayRefreshSnapshot(window).hz;
}

// Keep the fractional rate for frame pacing.
inline DisplayRefreshRate ReadDisplayRefreshRate(plume::RenderWindow window) {
#if defined(_WIN32)
  const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  UINT32 paths_count = 0, modes_count = 0;
  if (monitor && GetMonitorInfoW(monitor, &info) &&
      GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths_count, &modes_count) == ERROR_SUCCESS) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(paths_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modes_count);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths_count, paths.data(), &modes_count,
                           modes.data(), nullptr) == ERROR_SUCCESS) {
      for (UINT32 i = 0; i < paths_count; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[i].sourceInfo.adapterId;
        source.header.id = paths[i].sourceInfo.id;
        const auto rate = paths[i].targetInfo.refreshRate;
        if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS &&
            std::wcscmp(source.viewGdiDeviceName, info.szDevice) == 0 &&
            rate.Numerator && rate.Denominator) {
          return {rate.Numerator, rate.Denominator};
        }
      }
    }
  }
#elif defined(PLUME_SDL_VULKAN_ENABLED)
  const SDL_DisplayID display = window ? SDL_GetDisplayForWindow(window) : 0;
  const SDL_DisplayMode* mode = display ? SDL_GetCurrentDisplayMode(display) : nullptr;
  if (mode && mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0) {
    return {uint32_t(mode->refresh_rate_numerator), uint32_t(mode->refresh_rate_denominator)};
  }
#endif
  return {ReadDisplayRefreshHz(window), 1};
}

}  // namespace mcla::gpu

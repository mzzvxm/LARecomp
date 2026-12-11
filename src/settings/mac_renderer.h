#pragma once

#include <rex/settings_registry.h>

#include "gpu/renderer_choice.h"
#include "settings/batch_mode.h"

namespace larecomp::settings {

// Lock after the first file pass: the SDK reads the file again after OnConfigure.
template <typename Warn>
rex::Result<void> LockMacNativeRenderer(rex::ISettingsRegistry& settings, BatchMode mode, Warn warn) {
  if (mode == BatchMode::kNone) {
    if (auto driver = settings.Find("gpu.driver")) {
      const auto requested = (*driver)->GetText();
      if (mcla::gpu::AvailableDriver(requested, true, false) != requested) warn(requested);
    }
  }
  return settings.SetText(rex::SettingLayer::kLock, "gpu.driver", mode == BatchMode::kNone ? "larecomp" : "none");
}

}  // namespace larecomp::settings

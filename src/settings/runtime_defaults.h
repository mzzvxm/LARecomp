#pragma once

#include "settings/batch_mode.h"

#include <initializer_list>

namespace larecomp::settings {

#if defined(__APPLE__)
inline constexpr bool kStartupDefaultsAppleBuild = true;
#else
inline constexpr bool kStartupDefaultsAppleBuild = false;
#endif

// Apply the mode's defaults before deciding whether this is a headless batch action. The caller returns when this returns true.
template <typename SetDefault>
bool ApplyStartupDefaults(SetDefault set_default, BatchMode mode, bool apple = kStartupDefaultsAppleBuild) {
  if (apple && (mode == BatchMode::kNone || mode == BatchMode::kPrecachePipelines)) {
    set_default("mcla_gpu_upscaler", "metalfx");
    if (mode == BatchMode::kNone) set_default("mcla_gpu_metalfx_mode", "quality");
  }
  if (mode != BatchMode::kNone) {
    // No batch action opens a window, sound device, pad or graphics driver.
    for (const char* driver : {"ui.driver", "apu.driver", "hid.drivers", "gpu.driver"}) set_default(driver, "none");
    return true;
  }
  // The title's memory cap: the SDK's largest value, 512 MiB, instead of its default of 480. The game takes 477 MiB of title
  // memory when it starts, the same under any cap, and the SDK counts every later allocation and every new guest thread's
  // stack against the cap. Under 480 that leaves 3 MiB for the whole session: an online join with large mods loaded ran out,
  // a thread was refused and the game read a null pointer. A runtime.title_memory_mb in larecomp.toml, the environment or
  // the command line still wins (0 removes the cap). The log's "Title memory" line shows the cap in use (title_memory.h).
  set_default("runtime.title_memory_mb", "512");
  return false;
}

}  // namespace larecomp::settings

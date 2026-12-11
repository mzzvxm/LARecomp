#pragma once

namespace larecomp::settings {

template <typename SetDefault>
void ApplyRuntimeDefaults(SetDefault set_default) {
#if defined(__APPLE__)
  set_default("mcla_gpu_upscaler", "metalfx");
  set_default("mcla_gpu_metalfx_mode", "quality");
#endif
  // The title's memory cap: the SDK's largest value, 512 MiB, instead of its default of 480. The game takes 477 MiB of title
  // memory when it starts, the same under any cap, and the SDK counts every later allocation and every new guest thread's
  // stack against the cap. Under 480 that leaves 3 MiB for the whole session: an online join with large mods loaded ran out,
  // a thread was refused and the game read a null pointer. A runtime.title_memory_mb in larecomp.toml, the environment or
  // the command line still wins (0 removes the cap). The log's "Title memory" line shows the cap in use (title_memory.h).
  set_default("runtime.title_memory_mb", "512");
}

}  // namespace larecomp::settings

#pragma once

namespace mcla::gpu {

// XeSS-SR is probed before a player chooses it, on Windows only.
constexpr bool XeSSSrProbeEnabled(bool windows) { return windows; }
constexpr bool SkipAutomaticXess(bool debug_menu, bool skip) { return debug_menu && skip; }

}  // namespace mcla::gpu

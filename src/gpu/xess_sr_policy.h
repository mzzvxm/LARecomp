#pragma once

namespace mcla::gpu {

// XeSS-SR is probed before a player chooses it, on Windows only.
constexpr bool XeSSSrProbeEnabled(bool windows) { return windows; }

}  // namespace mcla::gpu

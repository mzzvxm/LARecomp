#pragma once

namespace mcla::gpu::latency {

struct ReflexSleepMode {
  bool enabled;
  bool boost;
  bool optimize_with_markers;
};

constexpr ReflexSleepMode D3D12ReflexSleepMode(bool on, bool boost) {
  // With Boost, marker optimization can make the driver sleep for milliseconds
  // even when the GPU is idle. Keep sending the markers and requesting high clocks.
  return {on, on && boost, on && !boost};
}

}  // namespace mcla::gpu::latency

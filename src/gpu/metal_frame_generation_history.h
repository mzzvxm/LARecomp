#pragma once

namespace mcla::gpu {

// MetalFX needs two encoded frames to prime its history after a reset.
class MetalFrameGenerationHistory {
 public:
  bool SuppressPresent(bool reset) {
    if (reset) frames_=0;
    if (frames_<2) { ++frames_; return true; }
    return false;
  }
 private:
  unsigned frames_=0;
};

}  // namespace mcla::gpu

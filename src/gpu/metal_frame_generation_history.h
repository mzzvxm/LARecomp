#pragma once

namespace mcla::gpu {

// A reset can produce three current-frame outputs before interpolation resumes.
class MetalFrameGenerationHistory {
 public:
  static constexpr unsigned kSuppressedFrames = 3;
  static bool CanGenerate(bool play_view) { return play_view; }
  bool SuppressPresent(bool reset) {
    if (reset) frames_=0;
    if (frames_<kSuppressedFrames) { ++frames_; return true; }
    return false;
  }
 private:
  unsigned frames_=0;
};

}  // namespace mcla::gpu

#pragma once

#include <cstdint>

namespace mcla::gpu {

// The game's vectors are in render pixels; MetalFX reads previous-color pixels.
inline float MetalFrameGenerationMotionScale(float scale, uint32_t render, uint32_t output) {
  return render ? scale * float(output) / float(render) : 0.0f;
}

// A reset can produce three current-frame outputs before interpolation resumes.
class MetalFrameGenerationHistory {
 public:
  static bool CanGenerate(bool play_view) { return play_view; }
  bool SuppressPresent(bool reset) {
    if (reset) frames_=0;
    if (frames_<3) { ++frames_; return true; }
    return false;
  }
 private:
  unsigned frames_=0;
};

}  // namespace mcla::gpu

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>

namespace mcla::gpu::metal_auto {

inline constexpr int kFastFps = 60;
inline constexpr int kSteadyFps = 30;
inline constexpr double kMaxFrameMs = 50.0;

// An estimate calibrated on an M4 with ten GPU cores. Other GPUs are estimates;
// neither a measured maximum nor a model can guarantee every future frame.
struct Model {
  double fixed_ms;
  double scene_ms_per_megapixel;
  double output_ms_per_megapixel;
  std::array<double, 3> p99_ratio;   // 1080p, 1440p, 2160p
  std::array<double, 3> worst_ratio;
  std::array<double, 5> generation_power;  // M1 through M5, per core relative to M4
};

inline constexpr Model kM4Model{
    11.5028115, 2.7652411, 1.9641486,
    {1.721, 1.650, 1.370}, {2.081, 1.909, 1.614},
    {0.740, 0.834, 0.859, 1.0, 1.35},
};

struct Candidate {
  uint32_t mode;
  uint32_t scene_width;
  uint32_t scene_height;
  bool supported;
};

struct Prediction {
  double gpu_ms;
  double display_ms;
  double p99_gpu_ms;
  double worst_gpu_ms;
  bool fast;
  bool steady;
};

struct Decision {
  uint32_t mode = 0;
  int fps = kSteadyFps;
  bool has_supported_mode = false;
  bool meets_target = false;
  std::array<Prediction, 5> predictions{};
};

// Check rounded render dimensions as well as the scaler's actual limits.
inline bool SupportedSize(uint32_t render_width, uint32_t render_height,
                          uint32_t output_width, uint32_t output_height,
                          double minimum, double maximum) {
  if (!render_width || !render_height || !output_width || !output_height ||
      !std::isfinite(minimum) || !std::isfinite(maximum) || minimum <= 0 || maximum < minimum)
    return false;
  const double x = double(output_width) / render_width;
  const double y = double(output_height) / render_height;
  return x >= minimum && x <= maximum && y >= minimum && y <= maximum;
}

inline double RatioAt(const std::array<double, 3>& ratios, uint32_t height) {
  if (height <= 1080) return ratios[0];
  if (height >= 2160) return ratios[2];
  const uint32_t lo = height <= 1440 ? 1080 : 1440;
  const uint32_t hi = height <= 1440 ? 1440 : 2160;
  const std::size_t i = height <= 1440 ? 0 : 1;
  return ratios[i] + double(height - lo) / double(hi - lo) * (ratios[i + 1] - ratios[i]);
}

// Candidates are sharpest first. Prefer a predicted 60 fps, then 30 fps. If
// none meets the budget, return the lightest supported mode and report that.
inline Decision Choose(const Model& model, uint32_t cores, uint32_t generation,
                       uint32_t width, uint32_t height, double refresh_hz,
                       const std::array<Candidate, 5>& candidates) {
  Decision result;
  if (!width || !height) return result;
  const uint32_t gen_idx = (generation >= 1 && generation <= model.generation_power.size())
                               ? generation
                               : uint32_t(model.generation_power.size());
  const double power = double(cores ? cores : 10) / 10.0 * model.generation_power[gen_idx - 1];
  if (!std::isfinite(power) || power <= 0) return result;
  const double refresh = std::isfinite(refresh_hz) && refresh_hz > 0 ? refresh_hz : 60.0;
  const double output_mp = double(width) * height / 1000000.0;
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    const auto& c = candidates[i];
    const double scene_mp = double(c.scene_width) * c.scene_height / 1000000.0;
    const double gpu = (model.fixed_ms + model.scene_ms_per_megapixel * scene_mp +
                        model.output_ms_per_megapixel * output_mp) / power;
    const double displayed = std::ceil(gpu * refresh / 1000.0 - 1e-9) * 1000.0 / refresh;
    const double p99 = gpu * RatioAt(model.p99_ratio, height);
    const double p99_displayed = std::ceil(p99 * refresh / 1000.0 - 1e-9) * 1000.0 / refresh;
    const double worst = gpu * RatioAt(model.worst_ratio, height);
    const bool valid = c.supported && c.scene_width && c.scene_height &&
                       std::isfinite(gpu) && gpu > 0 && std::isfinite(worst) && worst < kMaxFrameMs;
    result.predictions[i] = {gpu, displayed, p99, worst,
                             valid && displayed <= 1000.0 / kFastFps + 1e-9 &&
                                 p99_displayed <= 1000.0 / kFastFps + 1e-9,
                             valid && displayed <= 1000.0 / kSteadyFps + 1e-9};
    if (c.supported && c.scene_width && c.scene_height) {
      result.has_supported_mode = true;
      result.mode = c.mode;
    }
  }
  for (int fps : {kFastFps, kSteadyFps}) {
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      if (fps == kFastFps ? result.predictions[i].fast : result.predictions[i].steady) {
        result.mode = candidates[i].mode;
        result.fps = fps;
        result.meets_target = true;
        return result;
      }
    }
  }
  return result;
}

}  // namespace mcla::gpu::metal_auto

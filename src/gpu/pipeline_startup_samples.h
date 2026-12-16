#pragma once

#include <cstdint>
#include <vector>

namespace mcla::gpu {

inline std::vector<uint32_t> PipelineStartupSamples(uint32_t samples, bool has_upscaler_path) {
  std::vector<uint32_t> result{samples};
  if (has_upscaler_path && samples != 1) result.push_back(1);
  return result;
}

}  // namespace mcla::gpu

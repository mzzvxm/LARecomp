#pragma once

#include <cstdint>

namespace larecomp::settings {
enum class BatchMode : uint8_t {
  kNone, kBuildShaderPacks, kPrecachePipelines, kBuildCityPack,
  kBuildCityHit, kCheckCityHit, kProbeMachine
};
}  // namespace larecomp::settings

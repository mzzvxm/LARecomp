#pragma once

#include <cstdint>

namespace mc::cinematic {

struct SceneWheelReset {
    uint32_t count = 0;
    bool all = false;
};

struct SceneCaptureResets {
    uint64_t environment_epoch = 0;
    bool environment_map = false;
    bool car_reflection_history = false;
    bool ssr_history = false;
    SceneWheelReset wheels;
};

}  // namespace mc::cinematic

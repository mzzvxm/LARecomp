#pragma once

#if defined(__APPLE__)
#include <optional>
#include "gpu/gpu.h"
#include "gpu/upscale_modes.h"
#include "settings/ui_expr.h"

namespace mcla_menu {
template <typename ReadAvailability>
std::optional<larecomp::uiexpr::Value> MetalFxMenuFact(std::string_view path, ReadAvailability read) {
    using larecomp::uiexpr::Value;
    if (path != "live.metalfx_available" && path != "live.metalfx_modes" && path != "live.active_upscaler") return std::nullopt;
    const auto availability = read();
    if (path == "live.metalfx_available") return Value::Bool(availability.metalfx_probed && availability.metalfx);
    if (path == "live.metalfx_modes") {
        std::vector<Value> modes;
        for (uint32_t i = 0; i < mcla::gpu::kFsrModeCount; ++i)
            if (availability.metalfx_modes & (1u << i)) modes.push_back(Value::String(mcla::gpu::upscale_modes::kFsrModes[i].cvar));
        return Value::List(std::move(modes));
    }
    if (availability.running == mcla::gpu::Upscaler::kMetalFx) return Value::String("metalfx");
    return std::nullopt;
}
}  // namespace mcla_menu
#endif

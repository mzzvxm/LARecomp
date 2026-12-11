#pragma once

#if defined(__APPLE__)
#include <optional>
#include "gpu/gpu.h"
#include "settings/ui_expr.h"

namespace mcla_menu {
template <typename ReadAvailability>
std::optional<larecomp::uiexpr::Value> MetalFxMenuFact(std::string_view path, ReadAvailability read) {
    using larecomp::uiexpr::Value;
    if (path != "live.metalfx_available" && path != "live.active_upscaler") return std::nullopt;
    const auto availability = read();
    if (path == "live.metalfx_available") return Value::Bool(availability.metalfx_probed && availability.metalfx);
    if (availability.running == mcla::gpu::Upscaler::kMetalFx) return Value::String("metalfx");
    return std::nullopt;
}
}  // namespace mcla_menu
#endif

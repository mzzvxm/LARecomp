#pragma once

#if defined(__APPLE__)
#include <optional>
#include "gpu/gpu.h"
#include "gpu/upscale_modes.h"
#include "settings/ui_expr.h"

namespace mcla_menu {
template <typename ReadAvailability>
std::optional<larecomp::uiexpr::Value> MetalFxFrameGenerationFact(
    std::string_view path, std::string_view selected, ReadAvailability read) {
    using larecomp::uiexpr::Value;
    if (path == "features.frame_generation.fsr31" || path == "live.fsr_frame_generation_listed") return Value::Bool(false);
    if (path != "live.metalfx_frame_generation_listed" && path != "live.fsr_frame_generation_state" &&
        !(selected == "metalfx" && (path == "live.frame_generation_choice_available" ||
                                    path == "live.frame_generation_applying"))) return std::nullopt;
    const auto a = read();
    if (path == "live.metalfx_frame_generation_listed") return Value::Bool(a.probed && (a.available || a.failed));
    if (path == "live.fsr_frame_generation_state")
        return Value::String(a.failed ? "failed" : a.no_room ? "no_room" : a.recovering ? "recovering" : "ok");
    if (path == "live.frame_generation_choice_available") return Value::Bool(a.available);
    return Value::Bool(!a.failed && !a.no_room && a.available && !a.running);
}

template <typename ReadAvailability>
std::optional<larecomp::uiexpr::Value> MetalFxMenuFact(std::string_view path, ReadAvailability read) {
    using larecomp::uiexpr::Value;
    if (path != "live.metalfx_available" && path != "live.metalfx_modes" &&
        path != "live.metalfx_auto_mode" && path != "live.metalfx_auto_fps" &&
        path != "live.active_upscaler") return std::nullopt;
    const auto availability = read();
    if (path == "live.metalfx_available") return Value::Bool(availability.metalfx_probed && availability.metalfx);
    if (path == "live.metalfx_auto_mode" && !availability.metalfx_auto_chosen) return Value{};
    if (path == "live.metalfx_auto_fps")
        return availability.metalfx_auto_chosen ? Value::Number(availability.metalfx_auto_fps) : Value{};
    if (path == "live.metalfx_auto_mode")
        return Value::String(mcla::gpu::upscale_modes::InfoOf(mcla::gpu::Upscaler::kMetalFx,
                                                              availability.metalfx_auto_mode).cvar);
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

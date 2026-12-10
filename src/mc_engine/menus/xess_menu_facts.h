#pragma once

#include <optional>
#include "gpu/fg_xess_status.h"
#include "gpu/latency_xell_status.h"
#include "settings/ui_expr.h"

namespace mcla_menu {

template <typename Row> class MenuRowsLatch {
 public:
    void Capture(const Row* rows, int count) { rows_ = rows; count_ = count; captured_ = true; }
    bool Changed(const Row* rows, int count) const { return captured_ && (rows_ != rows || count_ != count); }
    bool Relayout(const Row* rows, int count, bool upscaling_changed, bool apply) {
        if (apply) { Capture(rows, count); return false; }
        return upscaling_changed || Changed(rows, count);
    }
    bool Captured() const { return captured_; }
    const Row* Rows(int& count) const { count = count_; return rows_; }
 private:
    const Row* rows_ = nullptr;
    int count_ = 0;
    bool captured_ = false;
};

struct XessMenuFacts {
    std::optional<bool> fg, fg_running, xell, xell_fg, xell_listed;
    bool xell_required = false;
};

inline XessMenuFacts ReadXessMenuFacts(mcla::gpu::XessFgAvailability fg,
                                      mcla::gpu::latency::XellAvailability xell) {
    using namespace mcla::gpu;
    using namespace mcla::gpu::latency;
    const auto capability = XessCapability(fg);
    const bool fg_known = capability != XessFgReason::kUnknown && capability != XessFgReason::kProbing;
    const bool xell_known = xell.reason != XellReason::kUnknown && xell.reason != XellReason::kPending &&
                            xell.reason != XellReason::kDisplayUnknown;
    return {fg_known ? std::optional{capability == XessFgReason::kReady} : std::nullopt,
            fg_known ? std::optional{fg.running} : std::nullopt,
            xell_known ? std::optional{xell.reason == XellReason::kReady} : std::nullopt,
            (xell_known || xell.fg_usable) ? std::optional{xell.fg_usable} : std::nullopt,
            xell.reason == XellReason::kUnknown ? std::nullopt : std::optional{XellStandaloneListed(xell.reason)},
            xell.required};
}

inline larecomp::uiexpr::Value XessMenuFact(std::string_view path, mcla::gpu::XessFgAvailability fg,
                                           mcla::gpu::latency::XellAvailability xell) {
    using larecomp::uiexpr::Value;
    const auto facts = ReadXessMenuFacts(fg, xell);
    const auto boolean = [](std::optional<bool> v) { return v ? Value::Bool(*v) : Value{}; };
    if (path == "features.frame_generation.xess") return boolean(facts.fg);
    if (path == "features.frame_generation.xess_reason") return Value::String(mcla::gpu::XessFgReasonText(fg.reason));
    if (path == "features.frame_generation.xess_multiplier_max") return fg.maximum ? Value::Number(fg.maximum) : Value{};
    if (path == "live.xess_multiplier") return fg.multiplier ? Value::Number(fg.multiplier) : Value{};
    if (path == "features.latency.xell") return boolean(facts.xell);
    if (path == "features.latency.xell_fg") return boolean(xell.fg_capability);
    if (path == "live.xell_fg") return boolean(facts.xell_fg);
    if (path == "features.latency.xell_listed") return boolean(facts.xell_listed);
    if (path == "live.xell_required") return Value::Bool(facts.xell_required);
    if (path == "live.xell_running") return Value::Bool(xell.running);
    if (path == "live.xell_display_same") return boolean(xell.display_same);
    if (path == "features.latency.xell_reason") return Value::String(mcla::gpu::latency::XellReasonText(xell.reason));
    return {};
}

}  // namespace mcla_menu

#pragma once
// One line with the rules of an online race, for the online window (F6).
#include <imgui.h>

#include "mc_engine/online/race_rules_core.h"
#include "mc_engine/ui/imgui_theme.h"

namespace larecomp::race_rules {

inline void DrawRules(const Rules& rules) {
    const auto rule = [](const char* name, bool on) {
        ImGui::TextDisabled("%s", name);
        ImGui::SameLine(0.0f, ImGui::CalcTextSize(" ").x);
        ImGui::TextColored(on ? mcla::ui::kColorCyan : mcla::ui::kColorTextDim, "%s", on ? "ON" : "OFF");
    };
    const float gap = ImGui::CalcTextSize("   ").x;
    rule("Two wheels", rules.two_wheels);
    ImGui::SameLine(0.0f, gap);
    rule("Hydraulics", rules.hydraulics);
    ImGui::SameLine(0.0f, gap);
    rule("Shifting", rules.shifting);
}

}  // namespace larecomp::race_rules

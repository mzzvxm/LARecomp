#include "wheel_setup.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>

#include <rex/ui/ui_system.h>

#include "mc_engine/modloader/modsbrowser/mod_browser_ui.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"
#include "mc_engine/wheel/wheel_setup_view.h"

namespace larecomp {

namespace {

using wheel::SetupCommand;
using wheel::setup::Step;

constexpr float kTextSize = 20.0f;
constexpr float kSmallTextSize = 16.0f;

class WheelSetupDialog final : public mcla::ui::PanelDialog {
public:
    explicit WheelSetupDialog(rex::ui::IUISystem& ui) : ui_(&ui) {}

protected:
    void OnDraw(ImGuiIO& io) override {
        if (!wheel::SetupIsOpen()) {
            if (shown_) Leave();
            return;
        }
        const wheel::SetupView v = wheel::ReadSetup();
        if (v.step == Step::kClosed) return;  // the wheel thread has not drawn the first page yet
        const auto now = std::chrono::steady_clock::now();
        if (!shown_) {
            shown_ = true;
            pad_block_.Set(true);
            opened_ = now;
            step_ = Step::kClosed;
            wheel::SendSetup(SetupCommand::kDrawn);  // a D-pad already down is no answer to the question
        }
        bool b_pressed = false;
        if (FeedBrowserGamepad(io, &b_pressed)) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
        // The press that opened the window (a pause menu row) is not a press on it.
        const bool ready = now - opened_ > std::chrono::milliseconds(300);
        const bool turned = v.step != step_ || v.text != text_;
        step_ = v.step;
        text_ = v.text;

        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                                ImVec2(0.5f, 0.5f));
        // A short window (a small one, or a high display scale) gets smaller text, tighter rows and less margin.
        small_ = io.DisplaySize.y < 460.0f;
        const float margin = small_ ? 16.0f : 40.0f;
        ImGui::SetNextWindowSize(
            ImVec2(std::min(io.DisplaySize.x - margin, 860.0f), std::min(io.DisplaySize.y - margin, 640.0f)),
            ImGuiCond_Always);
        const mcla::ui::Prompt prompts[] = {
            {v.can.back ? "BACK" : "CLOSE", mcla::ui::CloseKeyLabel("wheel setup"), mcla::ui::kPromptBack}};
        ImGui::PushFont(nullptr, small_ ? kSmallTextSize : kTextSize);
        const bool panel = mcla::ui::BeginPanel("###wheel_setup", "STEERING WHEEL SETUP", mcla::ui::PanelIcon::kGamepad,
                                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                                    ImGuiWindowFlags_NoScrollWithMouse,
                                                prompts);
        if (panel) {
            if (turned) ImGui::SetWindowFocus();
            const float footer = mcla::ui::PanelBottomReserve();
            const float buttons = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
            if (ImGui::BeginChild("##wheel_body", ImVec2(0.0f, ImGui::GetContentRegionAvail().y - footer - buttons),
                                  ImGuiChildFlags_NavFlattened)) {
                const float gap = ImGui::GetStyle().ItemSpacing.x;
                if (small_) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, 3.0f));
                Body(v, turned, ready);
                if (small_) ImGui::PopStyleVar();
            }
            ImGui::EndChild();
            Buttons(v, turned, ready);
        }
        const bool close_clicked = mcla::ui::EndPanel() == 0;
        ImGui::PopFont();
        const bool back = b_pressed || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if (ready && (close_clicked || (back && !ImGui::GetIO().WantTextInput))) {
            wheel::SendSetup(v.can.back ? SetupCommand::kBack : SetupCommand::kCancel);
        }
    }

private:
    void Body(const wheel::SetupView& v, bool turned, bool ready) {
        if (!v.wheel.empty()) ImGui::TextDisabled("%s", v.wheel.c_str());
        ImGui::TextWrapped("%s", v.text.c_str());
        if (!v.note.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, mcla::ui::kColorWarn);
            ImGui::TextWrapped("%s", v.note.c_str());
            ImGui::PopStyleColor();
        }
        if (!v.shifter.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, mcla::ui::kColorWarn);
            ImGui::TextWrapped("%s", v.shifter.c_str());
            ImGui::PopStyleColor();
        }
        if (!v.hint.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", v.hint.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        if (v.step == Step::kStart) Start(v, turned, ready);
        if (v.step == Step::kRotation) Rotation(v, ready);
        if (v.step == Step::kTest) {
            Test(v);
        } else if (v.step != Step::kStart && v.step != Step::kAsk && v.step != Step::kNoWheel &&
                   !(small_ && v.step == Step::kRotation)) {  // no room there, and no pedal to watch
            // While a step waits, a bar fills from where the axis was when the step began, so that only what the
            // player moves lights up (an untouched pedal resting at the end of its range would look half pressed).
            if (turned || start_.size() != v.bars.size()) {
                start_.clear();
                for (const wheel::SetupBar& bar : v.bars) start_.push_back(bar.value);
            }
            for (size_t i = 0; i < v.bars.size(); ++i) {
                Bar(v.bars[i].label.c_str(), v.bars[i].value, v.bars[i].centred, &start_[i]);
            }
            if (!v.pressed.empty()) ImGui::TextWrapped("Held: %s", v.pressed.c_str());
        }
    }

    void Start(const wheel::SetupView& v, bool turned, bool ready) {
        const struct { const char* label; SetupCommand command; } rows[] = {
            {"Set up everything", SetupCommand::kEverything},
            {"Only the center", SetupCommand::kCentre},
            {"Only the pedals", SetupCommand::kPedals},
            {"Only the buttons and shifter", SetupCommand::kButtons},
            {"Test the saved setup", SetupCommand::kTest},
        };
        for (int i = 0; i < int(std::size(rows)); ++i) {
            if (i == 0 && turned) ImGui::SetKeyboardFocusHere();
            const bool on = i == v.cursor;
            // Two to a line where five lines do not fit.
            if (small_ && i % 2 == 1) ImGui::SameLine();
            const float width = !small_ ? -1.0f
                                : i % 2 ? -1.0f
                                        : (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
            if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(rows[i].label, ImVec2(width, 0.0f)) && ready) wheel::SendSetup(rows[i].command);
            if (on) ImGui::PopStyleColor();
        }
    }

    void Rotation(const wheel::SetupView& v, bool ready) {
        const int chosen = v.rotation > 0 ? v.rotation : v.default_rotation;
        for (const int deg : {270, 360, 540, 900, 1080}) {
            char label[16];
            std::snprintf(label, sizeof(label), "%d", deg);
            if (deg != 270) ImGui::SameLine();
            const bool on = deg == chosen;
            if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(label, ImVec2(80.0f, 0.0f)) && ready) wheel::SendSetup(SetupCommand::kRotation, deg);
            if (on) ImGui::PopStyleColor();
        }
        int typed = chosen;
        ImGui::SetNextItemWidth(160.0f);
        if (ImGui::InputInt("degrees", &typed, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue) && ready) {
            wheel::SendSetup(SetupCommand::kRotation, typed);
        }
        ImGui::Spacing();
    }

    void Test(const wheel::SetupView& v) {
        if (!v.test_ready) {
            ImGui::TextDisabled("Waiting for the wheel...");
            return;
        }
        Bar("Steering", v.steer, true);
        Bar("Accelerator", v.throttle, false);
        Bar("Brake", v.brake, false);
        ImGui::TextWrapped("Buttons: %s", v.test_buttons.empty() ? "none" : v.test_buttons.c_str());
        ImGui::TextWrapped("%s", v.ffb.c_str());
    }

    // A name and a bar. A centred bar fills from the middle and the others from the left, unless `start` gives the
    // value to fill from; then a mark shows where the axis is now.
    static void Bar(const char* label, float value, bool centred, const float* start = nullptr) {
        const float width = ImGui::GetContentRegionAvail().x;
        const float name = width * 0.4f;
        const float x = ImGui::GetCursorPosX();
        ImGui::PushTextWrapPos(x + name - 8.0f);
        ImGui::TextUnformatted(label);
        ImGui::PopTextWrapPos();
        ImGui::SameLine(x + name);
        const ImVec2 low = ImGui::GetCursorScreenPos();
        const ImVec2 size(width - name - 4.0f, ImGui::GetTextLineHeight());
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(low, ImVec2(low.x + size.x, low.y + size.y), ImGui::GetColorU32(ImGuiCol_FrameBg));
        const auto place = [centred](float x) { return std::clamp(centred ? 0.5f + x * 0.5f : x, 0.0f, 1.0f); };
        const float from = start ? place(*start) : place(0.0f);
        const float to = place(value);
        draw->AddRectFilled(ImVec2(low.x + size.x * std::min(from, to), low.y),
                            ImVec2(low.x + size.x * std::max(from, to), low.y + size.y),
                            ImGui::GetColorU32(mcla::ui::kColorCyan));
        if (start) {
            const float x_now = low.x + std::clamp(size.x * to, 1.5f, size.x - 1.5f);
            draw->AddLine(ImVec2(x_now, low.y), ImVec2(x_now, low.y + size.y), ImGui::GetColorU32(ImGuiCol_Text), 3.0f);
        } else if (centred) {
            draw->AddLine(ImVec2(low.x + size.x * 0.5f, low.y), ImVec2(low.x + size.x * 0.5f, low.y + size.y),
                          ImGui::GetColorU32(ImGuiCol_Text));
        }
        draw->AddRect(low, ImVec2(low.x + size.x, low.y + size.y), ImGui::GetColorU32(ImGuiCol_Border));
        ImGui::Dummy(size);
    }

    void Buttons(const wheel::SetupView& v, bool turned, bool ready) {
        const char* next = v.step == Step::kDone   ? "Save"
                           : v.step == Step::kTest ? "Done"
                                                   : "Next";
        ImGui::Separator();
        // Four buttons share a narrow window's width.
        const float share = (ImGui::GetContentRegionAvail().x - 3.0f * ImGui::GetStyle().ItemSpacing.x) * 0.25f;
        const auto button = [&](const char* label, bool enabled, SetupCommand command, bool focus) {
            ImGui::BeginDisabled(!enabled);
            if (focus && enabled && turned) ImGui::SetKeyboardFocusHere();
            const float width = std::max(std::min(150.0f, share), ImGui::CalcTextSize(label).x + 24.0f);
            if (ImGui::Button(label, ImVec2(width, 0.0f)) && ready) wheel::SendSetup(command);
            ImGui::EndDisabled();
            ImGui::SameLine();
        };
        if (v.step == Step::kAsk) {
            // "Not now" has the focus: the question comes while the player is still pressing past the intro.
            button("Set it up", v.can.next, SetupCommand::kNext, false);
            button("Not now", true, SetupCommand::kCancel, true);
            button("Don't ask again", v.can.skip, SetupCommand::kSkip, false);
            ImGui::NewLine();
            return;
        }
        const bool has_next = v.step != Step::kStart && v.step != Step::kNoWheel && v.step != Step::kLeft &&
                              v.step != Step::kRight && v.step != Step::kButton && v.step != Step::kGear;
        if (v.can.back) button("Back", true, SetupCommand::kBack, has_next && !v.can.next && !v.can.skip);
        if (v.can.skip) button("Skip", true, SetupCommand::kSkip, !has_next);
        if (has_next) button(next, v.can.next, SetupCommand::kNext, true);
        button("Cancel", true, SetupCommand::kCancel, !has_next && !v.can.skip && v.step != Step::kStart);
        ImGui::NewLine();
    }

    void Leave() {
        shown_ = false;
        pad_block_.Set(false);
        auto& io = ui_->GetImGuiIO();
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ReleaseBrowserGamepad();
    }

    rex::ui::IUISystem* ui_;
    mcla::ui::InputBlock pad_block_;
    bool shown_ = false;
    bool small_ = false;
    Step step_ = Step::kClosed;
    std::string text_;
    std::vector<float> start_;
    std::chrono::steady_clock::time_point opened_{};
};

}  // namespace

void StartWheelSetupWindow(rex::ui::IUISystem& ui) { ui.AddDialog(std::make_unique<WheelSetupDialog>(ui)); }

}  // namespace larecomp

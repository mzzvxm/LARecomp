// larecomp - the compatibility renderer's pop-up
// GPL-3.0-only. See LICENSE-ADDITIONAL-TERMS.md for the section 7 terms.
#include "renderer_notice.h"

#include <algorithm>
#include <span>
#include <utility>

#include <imgui.h>

#include <rex/ui/ui_system.h>

#include "gpu/renderer_fallback.h"
#include "larecomp_dialog.h"
#include "mc_engine/ui/gamepad.h"
#include "mc_engine/ui/imgui_theme.h"

namespace larecomp {
namespace {

namespace fb = mcla::gpu::fallback;

// A button still held from starting the game must not answer for the player.
constexpr double kAcceptAfterSeconds = 0.6;

class RendererNoticeDialog final : public ui::ImGuiDialog {
 public:
  RendererNoticeDialog(bool can_go_back, std::function<void(bool)> answer)
      : can_go_back_(can_go_back), answer_(std::move(answer)) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    pad_.Feed(io);  // the SDK's input driver does not exist yet
    if (opened_ < 0.0) opened_ = ImGui::GetTime();
    const bool ready = ImGui::GetTime() - opened_ >= kAcceptAfterSeconds;

    constexpr float kScale = 1.15f;
    const float width = std::min(900.0f, std::max(520.0f, io.DisplaySize.x - 64.0f));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.08f, 0.50f, 0.48f, 0.55f));
    ImGui::PushFont(nullptr, mcla::ui::kBodySize * kScale);

    const mcla::ui::Prompt pad_prompts[] = {{"SELECT", "D-PAD"}, {"ACCEPT", "A"}};
    const mcla::ui::Prompt key_prompts[] = {{"SELECT", "UP/DOWN"}, {"ACCEPT", "ENTER"}};
    const std::span<const mcla::ui::Prompt> prompts = pad_.connected() ? std::span<const mcla::ui::Prompt>(pad_prompts)
                                                                       : std::span<const mcla::ui::Prompt>(key_prompts);

    const char* rows[2] = {fb::kNoticeBack, fb::kNoticeContinue};
    const int first = can_go_back_ ? 0 : 1;
    selected_ = std::clamp(selected_, first, 1);
    int chosen = -1;
    if (mcla::ui::BeginPanel("##larecomp_renderer_notice", fb::kNoticeTitle, mcla::ui::PanelIcon::kAlert,
                             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav,
                             prompts, mcla::ui::kTitleSize * kScale)) {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextUnformatted(fb::kNoticeText);
      if (!can_go_back_) {
        ImGui::Spacing();
        ImGui::TextUnformatted(fb::kNoticeLaunchOption);
      }
      ImGui::PopTextWrapPos();
      ImGui::Dummy(ImVec2(0.0f, 14.0f));

      ImDrawList* draw = ImGui::GetWindowDrawList();
      const float row_height = ImGui::GetTextLineHeight() + 16.0f;
      const bool mouse_moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
      for (int i = first; i < 2; ++i) {
        ImGui::PushID(i);
        if (ImGui::Selectable("##row", selected_ == i, ImGuiSelectableFlags_None, ImVec2(0.0f, row_height))) chosen = i;
        if (ImGui::IsItemHovered() && mouse_moved) selected_ = i;
        const ImVec2 low = ImGui::GetItemRectMin();
        const ImVec2 high = ImGui::GetItemRectMax();
        const ImU32 color = mcla::ui::DrawListRow(draw, low, high, selected_ == i);
        draw->AddText(ImVec2(low.x + 36.0f, low.y + (row_height - ImGui::GetTextLineHeight()) * 0.5f), color, rows[i]);
        ImGui::PopID();
      }
      ImGui::PopStyleVar();
    }
    const int clicked = mcla::ui::EndPanel();
    ImGui::PopFont();
    ImGui::PopStyleColor(3);

    const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    if (pressed(ImGuiKey_DownArrow) || pressed(ImGuiKey_GamepadDpadDown) || pressed(ImGuiKey_GamepadLStickDown)) selected_ = 1;
    if (pressed(ImGuiKey_UpArrow) || pressed(ImGuiKey_GamepadDpadUp) || pressed(ImGuiKey_GamepadLStickUp)) selected_ = first;
    if (clicked == 1 || pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter) || pressed(ImGuiKey_GamepadFaceDown)) chosen = selected_;

    if (chosen >= 0 && ready) {
      auto answer = std::move(answer_);
      Close();
      if (answer) answer(chosen == 0);
    }
  }

 private:
  const bool can_go_back_;
  std::function<void(bool)> answer_;
  int selected_ = 0;
  double opened_ = -1.0;
  mcla::ui::MenuGamepad pad_;
};

}  // namespace

void ShowRendererNotice(rex::ui::IUISystem& ui, bool can_go_back, std::function<void(bool)> answer) {
  // The UI system owns it from here and destroys it when it closes.
  (void)ui::ShowDialog<RendererNoticeDialog>(ui, can_go_back, std::move(answer));
}

}  // namespace larecomp

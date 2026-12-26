// larecomp - the pop-up for a damaged file
// GPL-3.0-only. See LICENSE-ADDITIONAL-TERMS.md for the section 7 terms.
#include "damaged_file_notice.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <span>
#include <thread>
#include <utility>

#include <imgui.h>

#include <rex/app/app.h>
#include <rex/ui/ui_system.h>

#include "larecomp_dialog.h"
#include "larecomp_log.h"
#include "mc_engine/hooks/damaged_file_core.h"
#include "mc_engine/ui/gamepad.h"
#include "mc_engine/ui/imgui_theme.h"

namespace larecomp::damaged {
namespace {

// A button still held from before must not close the game unread.
constexpr double kAcceptAfterSeconds = 0.8;

std::atomic<bool> g_drawn{false};

class DamagedFileDialog final : public ui::ImGuiDialog {
 public:
  DamagedFileDialog(std::string title, std::string text) : title_(std::move(title)), text_(std::move(text)) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    g_drawn.store(true);
    pad_.Feed(io);
    if (opened_ < 0.0) opened_ = ImGui::GetTime();

    constexpr float kScale = 1.15f;
    const float width = std::min(900.0f, std::max(520.0f, io.DisplaySize.x - 64.0f));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.08f, 0.50f, 0.48f, 0.55f));
    ImGui::PushFont(nullptr, mcla::ui::kBodySize * kScale);

    const mcla::ui::Prompt pad_prompts[] = {{"ACCEPT", "A"}};
    const mcla::ui::Prompt key_prompts[] = {{"ACCEPT", "ENTER"}};
    const std::span<const mcla::ui::Prompt> prompts = pad_.connected() ? std::span<const mcla::ui::Prompt>(pad_prompts)
                                                                       : std::span<const mcla::ui::Prompt>(key_prompts);
    bool chosen = false;
    if (mcla::ui::BeginPanel("##larecomp_damaged_file", title_.c_str(), mcla::ui::PanelIcon::kAlert,
                             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav,
                             prompts, mcla::ui::kTitleSize * kScale)) {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextUnformatted(text_.c_str());
      ImGui::PopTextWrapPos();
      ImGui::Dummy(ImVec2(0.0f, 14.0f));

      ImDrawList* draw = ImGui::GetWindowDrawList();
      const float row_height = ImGui::GetTextLineHeight() + 16.0f;
      chosen = ImGui::Selectable("##close", true, ImGuiSelectableFlags_None, ImVec2(0.0f, row_height));
      const ImVec2 low = ImGui::GetItemRectMin();
      const ImVec2 high = ImGui::GetItemRectMax();
      const ImU32 color = mcla::ui::DrawListRow(draw, low, high, true);
      draw->AddText(ImVec2(low.x + 36.0f, low.y + (row_height - ImGui::GetTextLineHeight()) * 0.5f), color, kButton);
    }
    const int clicked = mcla::ui::EndPanel();
    ImGui::PopFont();
    ImGui::PopStyleColor(3);

    const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    chosen = chosen || clicked == 0 || pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter) || pressed(ImGuiKey_GamepadFaceDown);
    if (chosen && ImGui::GetTime() - opened_ >= kAcceptAfterSeconds) {
      LARECOMP_APP_INFO("[damaged] closing the game from the pop-up");
      Close();
      rex::app::RequestShutdown(0);
    }
  }

 private:
  const std::string title_;
  const std::string text_;
  double opened_ = -1.0;
  mcla::ui::MenuGamepad pad_;
};

}  // namespace

void ShowDamagedFileNotice(rex::ui::IUISystem& ui, std::string title, std::string text) {
  ui.PostTask([&ui, title, text] { (void)ui::ShowDialog<DamagedFileDialog>(ui, title, text); });
  // The panel needs the game to keep drawing frames. If it has not been drawn after a while, say it in the system's own box.
  std::thread([&ui, title = std::move(title), text = std::move(text)] {
    std::this_thread::sleep_for(std::chrono::seconds(10));
    if (g_drawn.load()) return;
    ui.PostTask([&ui, title, text] {
      LARECOMP_APP_WARN("[damaged] nothing is drawing the pop-up; using the system's message box");
      ui.ShowMessage(rex::MessageType::kError, title, text);
      rex::app::RequestShutdown(0);
    });
  }).detach();
}

}  // namespace larecomp::damaged

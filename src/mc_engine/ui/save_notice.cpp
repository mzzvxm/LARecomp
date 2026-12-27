// SPDX-License-Identifier: GPL-3.0-only
// The panel behind save_notice.h. Takes no input.
#include "save_notice.h"

#include <atomic>
#include <chrono>
#include <memory>

#include <imgui.h>

#include "imgui_theme.h"
#include "overlay_support.h"

namespace mcla::ui {
namespace {

using Clock = std::chrono::steady_clock;

constexpr float kDisplaySeconds = 10.0f;

std::atomic<Clock::rep> g_shown_at{0};
std::atomic<const char*> g_words{""};

class SaveNoticeDialog final : public PanelDialog {
 protected:
  void OnDraw(ImGuiIO& io) override {
    const Clock::rep at = g_shown_at.load(std::memory_order_acquire);
    if (!at || Clock::now() - Clock::time_point(Clock::duration(at)) > std::chrono::duration<float>(kDisplaySeconds)) {
      return;
    }
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.78f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(440.0f, 0.0f), ImVec2(440.0f, io.DisplaySize.y));
    if (BeginPanel("##mcla_save_notice", "NOT SAVED", PanelIcon::kAlert,
                   ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                       ImGuiWindowFlags_AlwaysAutoResize,
                   {}, 25.0f)) {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextUnformatted(g_words.load(std::memory_order_relaxed));
      ImGui::PopTextWrapPos();
    }
    EndPanel();
  }
};

bool g_started = false;

}  // namespace

void ShowSaveNotice(bool refused, bool stays_open) {
  g_words.store(refused ? (stays_open ? "The game can't save right now, so it is still open."
                                      : "The game can't save right now.")
                        : (stays_open ? "The game couldn't be saved, so it is still open."
                                      : "The game couldn't be saved."),
                std::memory_order_relaxed);
  g_shown_at.store(Clock::now().time_since_epoch().count(), std::memory_order_release);
}

void ShowSaveReplaceNotice(bool quit) {
    g_words.store(quit ? "There is an older save here. Choose QUIT GAME again to replace it."
                       : "There is an older save here. Press SAVE GAME again to replace it.",
                  std::memory_order_relaxed);
    g_shown_at.store(Clock::now().time_since_epoch().count(), std::memory_order_release);
}

void StartSaveNotice(rex::ui::IUISystem& ui) {
  if (g_started) return;
  g_started = true;
  ui.AddDialog(std::make_unique<SaveNoticeDialog>());
}

}  // namespace mcla::ui

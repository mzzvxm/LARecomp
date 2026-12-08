#include "mod_file_toast.h"

#include "imgui_theme.h"
#include "overlay_support.h"
#include "settings/immortal.h"
#include "settings/larecomp_settings.h"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace mcla::ui {

namespace {

using Clock = std::chrono::steady_clock;

// Longer than the controller toast: there is more to read, and it comes up while
// the game is still starting.
constexpr float kDisplaySeconds = 15.0f;
constexpr float kFadeIn = 0.3f;
constexpr float kFadeOut = 0.5f;
constexpr size_t kMaxFilesShown = 4;
constexpr size_t kMaxPanelsShown = 3;  // fewer when the window is too short for them

constexpr std::string_view kPicturePrefix = "resources/ui/textures/garage/dyntextures/";

enum class Kind {
  kRefused,      // left out
  kReadFailure,  // built with a failed read, not cached
  kForced,       // would have been refused; model_mods_load_refused
};

struct RefusedFile {
  std::string mod;
  std::string file;
  std::string problem;
  Kind kind = Kind::kRefused;
};

std::mutex g_mutex;
std::vector<RefusedFile>& g_pending = larecomp::Leak<std::vector<RefusedFile>>();  // under g_mutex
std::atomic<bool> g_has_pending{false};

class ModFileToastDialog final : public PanelDialog {
 protected:
  void OnDraw(ImGuiIO& io) override {
    if (g_has_pending.exchange(false, std::memory_order_acquire)) {
      Take();
    }
    if (panels_.empty()) {
      return;
    }
    const Clock::time_point now = Clock::now();

    // The controller toast's side, at the other end of it: pads connect while the
    // game starts, and the two would cover each other.
    const std::string corner = larecomp::cvar::GetFlagByName("controller_toast_position");
    const bool right = corner.empty() || corner == "Top Right" || corner == "Bottom Right";
    const bool bottom = !(corner == "Bottom Left" || corner == "Bottom Right");

    constexpr float kMargin = 16.0f;
    constexpr float kWidth = 440.0f;
    constexpr float kGap = 8.0f;
    const float width = std::min(kWidth, io.DisplaySize.x - 2.0f * kMargin);
    float offset = 0.0f;
    float height = 0.0f;
    const size_t shown = std::min(panels_.size(), kMaxPanelsShown);
    for (size_t i = 0; i < shown; ++i) {
      Panel& panel = panels_[i];
      // One that would run off the window waits its turn, its time not started.
      // The one before it stands for its height, which is not known yet.
      if (i > 0 && !panel.started && offset + height > io.DisplaySize.y - 2.0f * kMargin) {
        break;
      }
      if (!panel.started) {
        panel.started = true;
        panel.since = now;
      }
      const float age = std::chrono::duration<float>(now - panel.since).count();
      const float alpha = std::clamp(
          std::min(age / kFadeIn, (kDisplaySeconds - age) / kFadeOut), 0.0f, 1.0f);

      const ImVec2 pos(right ? io.DisplaySize.x - kMargin : kMargin,
                       bottom ? io.DisplaySize.y - kMargin - offset : kMargin + offset);
      ImGui::SetNextWindowPos(pos, ImGuiCond_Always,
                              ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
      // A fixed width, so the long lines have somewhere to wrap.
      ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, io.DisplaySize.y));
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);

      char id[32];
      std::snprintf(id, sizeof(id), "##mcla_mod_file_toast_%zu", i);
      height = 0.0f;
      if (BeginPanel(id, panel.kind == Kind::kRefused ? "MOD FILE REFUSED" : "MOD LOAD WARNING",
                     PanelIcon::kAlert,
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_AlwaysAutoResize,
                     {}, 25.0f)) {
        height = ImGui::GetWindowHeight();
        DrawBody(panel, std::clamp(1.0f - age / kDisplaySeconds, 0.0f, 1.0f));
      }
      EndPanel();
      ImGui::PopStyleVar();
      offset += height + kGap;
    }

    std::erase_if(panels_, [now](const Panel& panel) {
      return panel.started &&
             std::chrono::duration<float>(now - panel.since).count() >= kDisplaySeconds;
    });
  }

 private:
  struct Panel {
    std::string mod;
    std::vector<RefusedFile> files;
    bool started = false;
    Clock::time_point since;
    Kind kind = Kind::kRefused;
  };

  static void DrawBody(const Panel& panel, float time_left) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(kColorYellow, "Mod: %s", panel.mod.c_str());
    // Each problem once, with its files under it: said per file, two panels did
    // not fit in a 900 pixel window.
    const size_t listed = std::min(panel.files.size(), kMaxFilesShown);
    for (size_t i = 0; i < listed; ++i) {
      const std::string& problem = panel.files[i].problem;
      const auto same = [&problem](const RefusedFile& file) { return file.problem == problem; };
      const auto begin = panel.files.begin();
      if (std::any_of(begin, begin + i, same)) {
        continue;
      }
      ImGui::TextColored(kColorBad, "%s", problem.c_str());
      for (size_t j = i; j < listed; ++j) {
        if (same(panel.files[j])) {
          ImGui::TextUnformatted(panel.files[j].file.c_str());
        }
      }
    }
    if (panel.files.size() > listed) {
      ImGui::Text("and %zu more", panel.files.size() - listed);
    }
    ImGui::TextDisabled(
        panel.kind == Kind::kForced
            ? "Loaded anyway because model_mods_load_refused is on. The game may crash, hang "
              "or show a black picture. Details are in the log."
        : panel.kind == Kind::kReadFailure
            ? "It may be missing or look wrong now. Nothing was cached for it: restart the "
              "game to build it again. If this keeps coming back, check that no other program "
              "is using the file. Details are in the log."
            : "Not loaded. Details are in the log; how to fix it is in the LARecomp wiki "
              "(Car Mods).");
    ImGui::PopTextWrapPos();

    // What is left of the time on screen.
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float full = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + full * time_left, at.y + 3.0f),
                                              ImGui::GetColorU32(kColorCyan));
    ImGui::Dummy(ImVec2(full, 3.0f));
  }

  // Moves the queued files into one panel per mod.
  void Take() {
    std::vector<RefusedFile> files;
    {
      std::lock_guard lock(g_mutex);
      files.swap(g_pending);
    }
    for (RefusedFile& file : files) {
      auto it = std::find_if(panels_.begin(), panels_.end(), [&file](const Panel& panel) {
        return !panel.started && panel.mod == file.mod && panel.kind == file.kind;
      });
      if (it == panels_.end()) {
        panels_.push_back({file.mod, {}, false, {}, file.kind});
        it = std::prev(panels_.end());
      }
      it->files.push_back(std::move(file));
    }
  }

  std::deque<Panel> panels_;
};

bool g_started = false;

}  // namespace

void ReportRefusedModFile(std::string mod, std::string archive_path, std::string problem) {
  // The garage pictures all share one long folder; what is under it names the file.
  std::string start = archive_path.substr(0, kPicturePrefix.size());
  for (char& c : start) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    else if (c == '\\') c = '/';
  }
  if (archive_path.size() > kPicturePrefix.size() && start == kPicturePrefix) {
    archive_path.erase(0, kPicturePrefix.size());
  }
  {
    std::lock_guard lock(g_mutex);
    g_pending.push_back({std::move(mod), std::move(archive_path), std::move(problem)});
  }
  g_has_pending.store(true, std::memory_order_release);
}

void ReportModReadFailure(std::string mod, std::string item, std::string problem) {
  {
    std::lock_guard lock(g_mutex);
    g_pending.push_back({std::move(mod), std::move(item), std::move(problem), Kind::kReadFailure});
  }
  g_has_pending.store(true, std::memory_order_release);
}

void ReportForcedModFile(std::string mod, std::string archive_path, std::string problem) {
  {
    std::lock_guard lock(g_mutex);
    g_pending.push_back({std::move(mod), std::move(archive_path), std::move(problem), Kind::kForced});
  }
  g_has_pending.store(true, std::memory_order_release);
}

void StartModFileToasts(rex::ui::IUISystem& ui) {
  if (g_started) return;
  g_started = true;
  ui.AddDialog(std::make_unique<ModFileToastDialog>());
}

}  // namespace mcla::ui

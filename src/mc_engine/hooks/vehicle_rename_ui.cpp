#include "vehicle_rename_ui.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>

#include <imgui.h>
#include <rex/ui/ui_system.h>

#include "larecomp_log.h"
#include "mc_engine/modloader/modsbrowser/mod_browser_ui.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"
#include "vehicle_rename_rules.h"

namespace larecomp {
namespace {

std::atomic<bool> g_open{false};   // asked for or on screen
std::atomic<bool> g_added{false};  // the dialog is in the UI system's list
std::mutex g_mutex;
std::string g_start_text;  // guarded: what the field starts with
bool g_fresh = false;      // guarded: a new request is waiting
const char* g_title = "";  // guarded
int g_owner = 0;           // guarded: who asked
std::string g_result;      // guarded
bool g_has_result = false;  // guarded

// Letters, digits, space and a few marks: what the game's list font draws and
// its Flash text does not read as markup.
int FilterChar(ImGuiInputTextCallbackData* data) {
    return data->EventChar < 128 && vehicle_rename::Allowed(char(data->EventChar)) ? 0 : 1;
}

class RenameDialog final : public mcla::ui::PanelDialog {
public:
    RenameDialog() { g_added.store(true); }
    ~RenameDialog() override {
        pad_block_.Set(false);
        g_added.store(false);
        g_open.store(false);
    }

protected:
    void OnDraw(ImGuiIO& io) override {
        if (!g_open.load()) return;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_fresh) {
                g_fresh = false;
                std::snprintf(text_, sizeof(text_), "%s", g_start_text.c_str());
                pad_block_.Set(true);
                focus_ = true;
                leaving_ = false;
                title_ = g_title;
                settle_ = kSettleFrames;
            }
        }
        if (leaving_) {
            Leave(io);
            return;
        }

        bool b_pressed = false;
        if (FeedBrowserGamepad(io, &b_pressed)) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;

        const float width = std::min(io.DisplaySize.x - 40.0f, 520.0f);
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
        const mcla::ui::Prompt prompts[] = {
            {"SAVE", "ENTER", mcla::ui::kPromptAccept},
            {"CANCEL", mcla::ui::CloseKeyLabel("rename window"), mcla::ui::kPromptBack}};
        bool save = false;
        if (mcla::ui::BeginPanel("###larecomp_rename", title_, mcla::ui::PanelIcon::kInfo,
                                 ImGuiWindowFlags_NoSavedSettings, prompts)) {
            if (focus_) ImGui::SetKeyboardFocusHere();
            focus_ = false;
            ImGui::SetNextItemWidth(-1.0f);
            save = ImGui::InputText("##name", text_, sizeof(text_),
                                    ImGuiInputTextFlags_EnterReturnsTrue |
                                        ImGuiInputTextFlags_CallbackCharFilter |
                                        ImGuiInputTextFlags_AutoSelectAll,
                                    FilterChar);
            // The field lets go of the keyboard on Alt or a click outside it, and
            // EnterReturnsTrue goes quiet with it. SAVE ENTER still has to hold.
            save = save || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                   ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
        }
        const int clicked = mcla::ui::EndPanel();

        // The press that opened the window (accept on a menu row) is not an answer:
        // accept counts once it has been up for a few frames.
        for (ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_GamepadFaceDown})
            if (ImGui::IsKeyDown(key) && settle_ > 0) settle_ = kSettleFrames;
        if (settle_ > 0) {
            --settle_;
            save = false;
        }

        const bool cancel = clicked == 1 || b_pressed || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if (cancel) {
            leaving_ = true;
        } else if (settle_ == 0 && (save || clicked == 0)) {
            const std::string name = vehicle_rename::Clean(text_);
            if (!name.empty()) {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_result = name;
                g_has_result = true;
            }
            leaving_ = true;
        }
    }

private:
    // The key or button that closed the window is still down. The game gets its
    // input back only when it is up: Enter is also the list's accept.
    void Leave(ImGuiIO& io) {
        bool b_pressed = false;
        FeedBrowserGamepad(io, &b_pressed);
        for (ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Escape,
                             ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight}) {
            if (ImGui::IsKeyDown(key)) return;
        }
        leaving_ = false;
        pad_block_.Set(false);
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ReleaseBrowserGamepad();
        g_open.store(false);
    }

    mcla::ui::InputBlock pad_block_;
    char text_[vehicle_rename::kNameBytes] = {};
    bool focus_ = false;
    bool leaving_ = false;
    static constexpr int kSettleFrames = 3;
    const char* title_ = "";
    int settle_ = 0;
};

}  // namespace

void StartVehicleRename(rex::ui::IUISystem& ui) {
    if (g_added.load()) return;
    ui.AddDialog(std::make_unique<RenameDialog>());
}

void OpenVehicleRename(const std::string& current, const char* title, int owner) {
    if (!g_added.load() || g_open.load()) return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_start_text = current;
        g_title = title;
        g_owner = owner;
        g_fresh = true;
        g_has_result = false;
    }
    g_open.store(true);
}

bool VehicleRenameCapturesInput() { return g_open.load(std::memory_order_relaxed); }

bool TakeVehicleRename(std::string& name, int owner) {
    if (g_open.load()) return false;  // not before the keys are up
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_has_result || g_owner != owner) return false;
    g_has_result = false;
    name = g_result;
    return true;
}

}  // namespace larecomp

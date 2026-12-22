// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// One window for everything online (F6): the server browser, friends, the
// player's profile with the online identity, and the mods. Each of them is
// still its own dialog; here they share the frame, the place on screen and the
// tab strip, and only one is up at a time. UI thread only.
//

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#include <imgui.h>

#include "mc_engine/ui/imgui_theme.h"
#include "larecomp_log.h"

namespace larecomp::hub {

enum Tab { kServers, kFriends, kProfile, kMods, kTabCount };

struct Page {
    void (*open)() = nullptr;
    void (*close)() = nullptr;
    bool (*is_open)() = nullptr;
};

struct State {
    Page pages[kTabCount];
    int last = kServers;
    int wanted = -1;  // the tab picked while the current one was drawing
    std::chrono::steady_clock::time_point switched{};
    bool shoulder_held = false;
    int badge = 0;  // friend requests waiting
};

inline State& Get() {
    static State state;
    return state;
}

inline constexpr const char* kTitle = "LARECOMP ONLINE";
inline constexpr const char* kWindowId = "###larecomp_hub";

inline void Register(Tab tab, Page page) { Get().pages[tab] = page; }

// A page that did not start (the mods, in a session without mods) has no tab.
inline bool HasPage(int tab) { return Get().pages[tab].open != nullptr; }

inline int NextTab(int tab, int step) {
    for (int i = 0; i < kTabCount; ++i) {
        tab = (tab + step + kTabCount) % kTabCount;
        if (HasPage(tab)) break;
    }
    return tab;
}

inline int OpenTab() {
    for (int i = 0; i < kTabCount; ++i)
        if (Get().pages[i].is_open && Get().pages[i].is_open()) return i;
    return -1;
}

// Shows `tab`, closing whichever other one is up.
inline void Show(Tab tab) {
    if (!HasPage(tab)) return;
    State& s = Get();
    const int open = OpenTab();
    LARECOMP_APP_INFO("[hub] tab {} (was {})", int(tab), open);
    if (open >= 0 && open != tab) s.pages[open].close();
    s.last = tab;
    if (open != tab) s.pages[tab].open();
}

// The key: closes the window, or opens it on the tab it was left on.
inline void Toggle() {
    const int open = OpenTab();
    if (open >= 0)
        Get().pages[open].close();
    else
        Show(Tab(HasPage(Get().last) ? Get().last : NextTab(Get().last, 1)));
}

// Same size and place for every tab, so switching reads as one window.
inline void PlaceWindow(const ImGuiIO& io) {
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(
        ImVec2(std::min(io.DisplaySize.x - 40.0f, 1100.0f), std::min(io.DisplaySize.y - 40.0f, 680.0f)),
        ImGuiCond_Always);
}

// First thing inside the panel. A click or LB/RB only notes the tab: call
// Apply after the panel has ended.
inline void TabStrip(Tab current) {
    State& s = Get();
    s.last = current;
    const char* names[kTabCount] = {"Servers", "Friends", "My profile", "Mods"};
    const bool pad = std::strcmp(mcla::ui::CloseKeyLabel("online window"), "ESC") != 0;
    const bool left = ImGui::IsKeyDown(ImGuiKey_GamepadL1), right = ImGui::IsKeyDown(ImGuiKey_GamepadR1);
    const auto now = std::chrono::steady_clock::now();
    // One step per press; the pause covers the pads being handed to the next tab.
    if ((left || right) && !s.shoulder_held && now - s.switched > std::chrono::milliseconds(250))
        s.wanted = NextTab(current, left ? -1 : 1);
    s.shoulder_held = left || right;

    if (pad) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("LB");
        ImGui::SameLine();
    }
    ImGui::PushFont(nullptr, mcla::ui::kSmallSize);
    for (int i = 0, shown = 0; i < kTabCount; ++i) {
        if (!HasPage(i)) continue;
        if (shown++) ImGui::SameLine();
        char label[48];
        if (i == kFriends && s.badge)
            std::snprintf(label, sizeof(label), "%s (%d)###hubtab%d", names[i], s.badge, i);
        else
            std::snprintf(label, sizeof(label), "%s###hubtab%d", names[i], i);
        const bool on = i == current;
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button(label) && !on) s.wanted = i;
        if (on) ImGui::PopStyleColor();
    }
    if (pad) {
        ImGui::SameLine();
        ImGui::TextDisabled("RB");
    }
    ImGui::PopFont();
    ImGui::Separator();
}

inline void Apply() {
    State& s = Get();
    if (s.wanted < 0) return;
    const Tab tab = Tab(s.wanted);
    s.wanted = -1;
    s.switched = std::chrono::steady_clock::now();
    s.shoulder_held = true;
    Show(tab);
}

// A narrow page keeps to the middle of the wide window. Starts a child that the
// pad walks into without an extra press; end it with ImGui::EndChild().
inline bool BeginColumn(const char* id, float width, float height) {
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > width) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - width) * 0.5f);
    return ImGui::BeginChild(id, ImVec2(std::min(avail, width), height), ImGuiChildFlags_NavFlattened);
}

}  // namespace larecomp::hub

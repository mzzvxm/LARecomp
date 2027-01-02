#include "mc_engine/wheel/wheel_setup_view.h"
#include "browser_ui.h"

#include "../friends/friends.h"
#include "../friends/friends_ui.h"
#include "mc_engine/online/vote_kick/vote_kick.h"
#include "mc_engine/ui/hub.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include "mc_engine/online/chat/chat.h"

#include "settings/larecomp_settings.h"
#include "mc_engine/modloader/mod_session_setting.h"
#include <rex/platform/file.h>
#include <rex/ui/ui_system.h>
#define LARECOMP_BROWSER_HAS_ICON 1

#include "larecomp_log.h"
#include "profile/larecomp_profile_store.h"
#include "../online_enabled.h"
#include "../online_toast.h"
#include "../online_preflight.h"
#include "../online_version.h"
#include "../race_rules_ui.h"
#include "../relay_info.h"
#include "../server_alias.h"
#include "../server_auto.h"
#include "../server_auto_game.h"
#include "../system_link.h"
#include "browser_client.h"
#include "browser_join.h"
#include "join_server.h"
#include "../../modloader/modsbrowser/mod_browser_ui.h"
#include "../../modloader/modsbrowser/mod_download.h"
#include "../identity/identity_client.h"
#include "../identity/identity_ui.h"
#include "mc_engine/hooks/vehicle_rename_ui.h"
#include "mc_engine/core/restart.h"
#include "mc_engine/ui/overlay_support.h"
#include "mc_engine/input/input_state.h"
#include "mc_engine/ui/gamepad.h"
#include "mc_engine/ui/imgui_theme.h"


namespace larecomp {
namespace {

namespace br = browser;
using Clock = std::chrono::steady_clock;

std::atomic<bool> g_open{false};
std::atomic<bool> g_open_asked{false};

// --------------------------------------------------------------- config ---

std::filesystem::path ConfigPath() { return rex::platform::GetExecutableFolder() / "larecomp.toml"; }

// Live cvar and larecomp.toml together: the game rewrites the toml from the
// live cvars when it exits, and the file is what the next boot reads.
void SaveSetting(const char* name, const std::string& toml_value, const std::string& live_value) {
    larecomp::cvar::SetFlagByName(name, live_value);
    std::vector<profiles::ConfigEdit> edits;
    edits.push_back({name, toml_value});
    if (!profiles::EditConfig(ConfigPath(), edits))
        LARECOMP_APP_WARN("[browser] could not write {} to larecomp.toml", name);
}

void SaveString(const char* name, const std::string& value) {
    SaveSetting(name, profiles::QuoteTomlString(value), value);
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> SplitList(const std::string& s) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t comma = s.find(',', pos);
        if (comma == std::string::npos) comma = s.size();
        std::string item = s.substr(pos, comma - pos);
        item.erase(std::remove_if(item.begin(), item.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }),
                   item.end());
        if (!item.empty()) out.push_back(item);
        pos = comma + 1;
    }
    return out;
}

std::string JoinList(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& i : v) s += (s.empty() ? "" : ",") + i;
    return s;
}

// The relay the game is connected to (or would connect to), as host:port.
std::string CurrentRelay() {
    std::string host;
    uint16_t port = 0;
    relay_info::ConfiguredServer(host, port);
    return host + ":" + std::to_string(port);
}

std::string VipText(uint32_t vip) {
    char b[20];
    std::snprintf(b, sizeof(b), "%u.%u.%u.%u", vip >> 24, (vip >> 16) & 0xFF, (vip >> 8) & 0xFF, vip & 0xFF);
    return b;
}

ImVec4 PingColor(int ms) {
    if (ms < 0) return mcla::ui::kColorTextDim;
    if (ms < 80) return mcla::ui::kColorGood;
    if (ms < 160) return mcla::ui::kColorWarn;
    return mcla::ui::kColorBad;
}

// ------------------------------------------------------------- gamepad ---

// The pad reaches the game through the SDK's input system, which this window
// switches off while it is open, so the window reads the pads itself
// (ui/gamepad.h: Xbox pads through XInput with a slow retry for empty slots,
// every other pad through SDL) and hands them to ImGui's own gamepad
// navigation. Returns whether a pad is connected. What it read also goes to the
// input state (a pad picked up inside the dialog makes the pad the active device,
// so the CLOSE prompt says B or CIRCLE): the SDK hands the game a pad at rest
// while the dialog is open, so nothing else sees it.
bool FeedGamepad(ImGuiIO& io, bool* b_pressed) {
    *b_pressed = false;
    static uint16_t last_buttons = 0;
    const padfeed::PadSample pad = mcla::ui::ReadOverlayPads();
    larecomp::input::NoteOverlayPad(pad.connected, pad.buttons, pad.lx, pad.ly, pad.rx, pad.ry);
    if (!pad.connected) {
        last_buttons = 0;
        return false;
    }
    const uint16_t b = pad.buttons;
    struct Map {
        uint16_t bit;
        ImGuiKey key;
    };
    static const Map kMap[] = {
        {0x0001, ImGuiKey_GamepadDpadUp},    {0x0002, ImGuiKey_GamepadDpadDown},
        {0x0004, ImGuiKey_GamepadDpadLeft},  {0x0008, ImGuiKey_GamepadDpadRight},
        {0x0010, ImGuiKey_GamepadStart},     {0x0020, ImGuiKey_GamepadBack},
        {0x0100, ImGuiKey_GamepadL1},        {0x0200, ImGuiKey_GamepadR1},
        {0x1000, ImGuiKey_GamepadFaceDown},  {0x2000, ImGuiKey_GamepadFaceRight},
        {0x4000, ImGuiKey_GamepadFaceLeft},  {0x8000, ImGuiKey_GamepadFaceUp},
    };
    for (const auto& m : kMap) io.AddKeyEvent(m.key, (b & m.bit) != 0);
    auto stick = [&](ImGuiKey neg_key, ImGuiKey pos_key, float v) {
        float n = 0.0f, p = 0.0f;
        padfeed::ApplyDeadZone(v, 0.25f, &n, &p);
        io.AddKeyAnalogEvent(neg_key, n > 0.0f, n);
        io.AddKeyAnalogEvent(pos_key, p > 0.0f, p);
    };
    stick(ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight, pad.lx);
    stick(ImGuiKey_GamepadLStickDown, ImGuiKey_GamepadLStickUp, pad.ly);
    stick(ImGuiKey_GamepadRStickLeft, ImGuiKey_GamepadRStickRight, pad.rx);
    stick(ImGuiKey_GamepadRStickDown, ImGuiKey_GamepadRStickUp, pad.ry);
    *b_pressed = (b & 0x2000) && !(last_buttons & 0x2000);
    last_buttons = b;
    return true;
}

// ------------------------------------------------------------- the room ---

// What to do on a server: a room (vip), or play there in a mode (any session
// of it, or host one).
enum Kind { kRoom = 0, kCruise = 1, kRace = 2 };

struct Pending {
    std::string address;
    uint32_t vip = 0;
    std::string label;
    int kind = kRoom;
    bool valid() const { return !address.empty() && (vip || kind != kRoom); }
};

// address|vip|label|kind (kind absent = a room, as the first version wrote it).
Pending ParsePending(const std::string& s) {
    Pending p;
    const size_t a = s.find('|');
    const size_t b = a == std::string::npos ? std::string::npos : s.find('|', a + 1);
    if (b == std::string::npos) return p;
    const size_t c = s.find('|', b + 1);
    p.address = s.substr(0, a);
    p.vip = uint32_t(std::strtoul(s.substr(a + 1, b - a - 1).c_str(), nullptr, 10));
    p.label = s.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1);
    if (c != std::string::npos) p.kind = std::atoi(s.c_str() + c + 1);
    if (p.kind < kRoom || p.kind > kRace) p.kind = kRoom;
    return p;
}

std::string PendingText(const Pending& p) {
    return p.address + "|" + std::to_string(p.vip) + "|" + p.label + "|" + std::to_string(p.kind);
}

class BrowserDialog;
BrowserDialog* g_dialog = nullptr;

class BrowserDialog final : public mcla::ui::PanelDialog {
public:
    explicit BrowserDialog(rex::ui::IUISystem& ui) : ui_(&ui) {
        g_dialog = this;
        hub::Register(hub::kServers, {[] { if (g_dialog) g_dialog->Open_(); },
                                      [] { if (g_dialog) g_dialog->Close_(); },
                                      [] { return g_open.load(); }});
        pending_ = ParsePending(larecomp::cvar::GetFlagByName("server_browser_pending"));
        if (pending_.valid()) {
            // Offered once, right after the restart it asked for.
            SaveString("server_browser_pending", "");
            pending_until_ = Clock::now() + std::chrono::minutes(3);
        }
    }

    ~BrowserDialog() override {
        g_dialog = nullptr;
        pad_block_.Set(false);
    }

    void Toggle() {
        if (g_open.load())
            Close_();
        else
            hub::Show(hub::kServers);
    }

protected:
    void OnDraw(ImGuiIO& io) override {
        if (g_open_asked.exchange(false) && !g_open.load()) hub::Show(hub::kServers);
        if (!shown_at_start_ && larecomp::cvar::GetFlagByName("server_browser_open_at_start") == "true" &&
            br::WorldReady()) {
            shown_at_start_ = true;
            hub::Show(hub::kServers);
        }
        if (pending_.valid() && !g_open.load() && Clock::now() < pending_until_ &&
            SystemLinkOnlineConnected() && br::WorldReady() && !pending_opened_) {
            pending_opened_ = true;
            hub::Show(hub::kServers);
        }

        DrawJoinStrip(io);
        if (!g_open.load()) return;

        TakeIcons();
        snapshot_ = client_.Take();

        bool b_pressed = false;
        const bool pad = FeedGamepad(io, &b_pressed);
        if (pad) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;

        hub::PlaceWindow(io);
        // The word follows the device the player used last (B, CIRCLE or ESC), not whether a pad is plugged in.
        const mcla::ui::Prompt prompts[] = {{"CLOSE", mcla::ui::CloseKeyLabel("server browser"), mcla::ui::kPromptBack}};
        // Dense screen: rows a step smaller, like the game's mission lists.
        ImGui::PushFont(nullptr, mcla::ui::kSmallSize);
        if (mcla::ui::BeginPanel(hub::kWindowId, hub::kTitle, mcla::ui::PanelIcon::kInfo,
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                     ImGuiWindowFlags_NoScrollWithMouse,
                                 prompts)) {
            if (first_frame_) {
                ImGui::SetWindowFocus();
                first_frame_ = false;
            }
            hub::TabStrip(hub::kServers);
            DrawJoinServerFailure();
            DrawVersionNotice();
            DrawNameNotice();
            DrawToolbar();
            ImGui::Spacing();
            const float left_w = std::max(340.0f, ImGui::GetContentRegionAvail().x * 0.44f);
            const bool rejoin = pending_.valid() && Clock::now() < pending_until_;
            const float body_h = ImGui::GetContentRegionAvail().y - mcla::ui::PanelBottomReserve() -
                                 (rejoin ? ImGui::GetFrameHeightWithSpacing() : 0.0f);
            // Flattened: the pad walks from the list into the details and back.
            const ImGuiChildFlags pane = ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened;
            ImGui::BeginChild("##left", ImVec2(left_w, body_h), ImGuiChildFlags_NavFlattened);
            DrawAuto();
            ImGui::BeginChild("##servers", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()), pane);
            DrawServerList();
            ImGui::EndChild();
            DrawAddServer();
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginChild("##details", ImVec2(0, body_h), pane);
            DrawDetails();
            ImGui::EndChild();
            if (rejoin) DrawRejoin();
            DrawModsPopup();
        }
        const bool close_clicked = mcla::ui::EndPanel() == 0;
        ImGui::PopFont();

        const bool typing = ImGui::GetIO().WantTextInput;
        const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        if (hub::CloseKeyPressed() ||
            close_clicked || ((b_pressed || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) && !typing && !popup))
            Close_();
        else
            hub::Apply();
    }

private:
    void Open_() {
        g_open.store(true);
        pad_block_.Set(true);
        first_frame_ = true;
        client_.SetAutoRefresh(true);
        LARECOMP_APP_INFO("[browser] opened");
    }

    void Close_() {
        g_open.store(false);
        pad_block_.Set(false);
        client_.SetAutoRefresh(false);
        br::JoinServerClearFailure();
        auto& io = ui_->GetImGuiIO();
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ReleaseBrowserGamepad();
        LARECOMP_APP_INFO("[browser] closed");
    }

    // Why --join_server could not join (join_server.h): in red above the list until the player dismisses it or closes the window.
    void DrawJoinServerFailure() {
        const std::string failure = br::JoinServerFailureText();
        if (failure.empty()) return;
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(mcla::ui::kColorBad, "Could not join: %s", failure.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::SmallButton("Dismiss")) br::JoinServerClearFailure();
        ImGui::Separator();
    }

    // Why the rooms of the server in use stay empty: it has not verified the player's name.
    void DrawNameNotice() {
        const std::vector<const char*> lines = larecomp::identity::CurrentNameNotice();
        if (lines.empty()) return;
        for (const char* line : lines) ImGui::TextColored(mcla::ui::kColorBad, "%s", line);
        ImGui::Separator();
    }

    void DrawVersionNotice() {
        if (version_notice_.empty()) return;
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(mcla::ui::kColorBad, "%s", version_notice_.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::SmallButton("Dismiss")) version_notice_.clear();
        ImGui::Separator();
    }

    // The game's pre-connect version check for a relay (a browser Play, Join or
    // mods restart), read from the fit this window already holds. Unknown/old
    // relays are compatible; no network or name lookup runs on the UI thread.
    bool CheckRelayVersion(const br::ServerView& s) {
        const larecomp::online_version::PreflightResult refusal =
            larecomp::online_version::PreflightForFit(s.online_fit);
        if (!refusal) {
            version_notice_.clear();
            return true;
        }
        version_notice_ = refusal.message;
        LARECOMP_APP_WARN("[browser] {}: {}", s.address, refusal.message);
        larecomp::OnlineToastNotice(refusal.message);
        return false;
    }

    // A new icon becomes a texture here, on the UI thread, in the draw (the ImGui context is current).
    void TakeIcons() {
        for (auto& up : client_.TakeIcons()) {
#if defined(LARECOMP_BROWSER_HAS_ICON)
            // The header is read before the decoder allocates what it says (a 64 KB file can claim a huge picture).
            auto tex = br::PngHeaderFits(up.png.data(), up.png.size(), br::kIconMaxSide)
                           ? mcla::ui::IconTexture::FromEncoded(up.png.data(), up.png.size(), br::kIconMaxSide)
                           : nullptr;
            if (!tex) {
                LARECOMP_APP_WARN("[browser] icon of {} could not be decoded", up.address);
                continue;
            }
            icons_[up.address] = std::move(tex);
#else
            (void)up;
#endif
        }
    }

    // The icon of a server, or null (none yet).
    mcla::ui::IconTexture* Icon(const std::string& address) const {
        auto it = icons_.find(address);
        return it == icons_.end() ? nullptr : it->second.get();
    }

    bool Matches(const br::ServerView& s) const {
        if (hide_empty_ && s.players == 0 && s.rooms == 0 && s.room_list.empty()) return false;
        if (search_[0] == 0) return true;
        const std::string needle = Lower(search_);
        if (Lower(s.name).find(needle) != std::string::npos) return true;
        if (Lower(s.tags).find(needle) != std::string::npos) return true;
        if (Lower(s.description).find(needle) != std::string::npos) return true;
        if (Lower(s.address).find(needle) != std::string::npos) return true;
        for (const auto& r : s.room_list)
            if (Lower(r.gamertag).find(needle) != std::string::npos || Lower(r.name).find(needle) != std::string::npos)
                return true;
        return false;
    }

    // The one thing a screen is opened for, in the game's yellow.
    static bool Primary(const char* label, const ImVec2& size = ImVec2(0, 0)) {
        ImGui::PushStyleColor(ImGuiCol_Button, mcla::ui::kColorYellow);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.96f, 0.35f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.75f, 0.0f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.05f, 1.0f));
        const bool pressed = ImGui::Button(label, size);
        ImGui::PopStyleColor(4);
        return pressed;
    }

    static float ButtonWidth(const char* label) {
        return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    }

    // Three bars and the number: how good a connection is at a glance.
    static float PingWidth() {
        return 22.0f + ImGui::CalcTextSize("999 ms").x;
    }

    static void Ping(ImVec2 at, int ms) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float line = ImGui::GetTextLineHeight();
        const int lit = ms < 0 ? 0 : ms < 80 ? 3 : ms < 160 ? 2 : 1;
        const ImU32 on = ImGui::GetColorU32(PingColor(ms));
        const ImU32 off = ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 0.15f));
        for (int i = 0; i < 3; ++i) {
            const float h = line * (0.35f + 0.22f * float(i));
            const ImVec2 low(at.x + float(i) * 6.0f, at.y + line - h - 2.0f);
            draw->AddRectFilled(low, ImVec2(low.x + 4.0f, at.y + line - 2.0f), i < lit ? on : off);
        }
        const std::string text = ms < 0 ? "-" : std::to_string(ms) + " ms";
        draw->AddText(ImVec2(at.x + 22.0f, at.y), on, text.c_str());
    }

    static std::string Count(int n, const char* one, const char* many) {
        return std::to_string(n) + " " + (n == 1 ? one : many);
    }

    // Everyone connected to the server, in a room or not, and the rooms. Never "in": most may be in no room.
    static std::string Facts(const br::ServerView& s) {
        if (!s.players) return "Empty";
        std::string out = std::to_string(s.players) + " online";
        if (Rooms(s)) out += " - " + Count(Rooms(s), "room", "rooms");
        return out;
    }
    static int Rooms(const br::ServerView& s) { return s.legacy ? s.rooms : int(s.room_list.size()); }

    void DrawToolbar() {
        const char* sorts[] = {"Best ping", "Most players", "Name"};
        const char* refresh = snapshot_.refreshing ? "Refreshing...###refresh" : "Refresh###refresh";
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float sort_w = ImGui::CalcTextSize("Most players").x + ImGui::GetFrameHeight() + 24.0f;
        const float tick = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x;
        const float right = sort_w + tick + ImGui::CalcTextSize("With players").x +
                            ImGui::CalcTextSize("Refreshing...").x + ImGui::GetStyle().FramePadding.x * 2.0f + gap * 3.0f;
        ImGui::SetNextItemWidth(std::max(160.0f, ImGui::GetContentRegionAvail().x - right));
        ImGui::InputTextWithHint("##search", "Search a server or a player", search_, sizeof(search_));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(sort_w);
        ImGui::Combo("##sort", &sort_, sorts, 3);
        ImGui::SameLine();
        ImGui::Checkbox("With players", &hide_empty_);
        ImGui::SameLine();
        if (ImGui::Button(refresh, ImVec2(-1.0f, 0.0f))) client_.Refresh();
        if (!snapshot_.master_status.empty()) ImGui::TextDisabled("%s", snapshot_.master_status.c_str());
    }

    void DrawServerList() {
        if (!larecomp::OnlineEnabled()) return;
        std::vector<const br::ServerView*> mine, others, offline;
        for (const auto& s : snapshot_.servers) {
            if (!Matches(s)) continue;
            if (s.queried && !s.answered)
                offline.push_back(&s);
            else if (s.favorite)
                mine.push_back(&s);
            else
                others.push_back(&s);
        }
        const auto order = [&](const br::ServerView* a, const br::ServerView* b) {
            if (sort_ == 1 && a->players != b->players) return a->players > b->players;
            if (sort_ == 2) return Lower(a->name) < Lower(b->name);
            const int pa = a->ping_ms < 0 ? 1 << 20 : a->ping_ms, pb = b->ping_ms < 0 ? 1 << 20 : b->ping_ms;
            return pa < pb;
        };
        std::stable_sort(mine.begin(), mine.end(), order);
        std::stable_sort(others.begin(), others.end(), order);
        // Something is on the right from the start: the server the game is on, else the first one up.
        if (selected_.empty()) {
            const std::string current = CurrentRelay();
            for (const auto* group : {&mine, &others})
                for (const br::ServerView* s : *group)
                    if (s->answered && (selected_.empty() || s->address == current)) selected_ = s->address;
        }
        if (mine.empty() && others.empty()) {
            ImGui::Spacing();
            ImGui::TextWrapped("%s", snapshot_.refreshing ? "Looking for servers..."
                                     : search_[0] || hide_empty_ ? "Nothing matches. Clear the search or the filter."
                                                                  : "No server is answering.");
            if (!snapshot_.refreshing)
                ImGui::TextDisabled("Add one with its address below.");
        }
        // The game's list row (teal bar and cursor) instead of the flat fill.
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ListGroup("MY SERVERS", mine);
        ListGroup("SERVERS", others);
        if (!offline.empty()) {
            ImGui::Spacing();
            const std::string label = "Offline (" + std::to_string(offline.size()) + ")###offline";
            if (ImGui::CollapsingHeader(label.c_str()))
                for (const br::ServerView* s : offline) ListRow(*s);
        }
        ImGui::PopStyleColor(2);
    }

    void ListGroup(const char* title, const std::vector<const br::ServerView*>& rows) {
        if (rows.empty()) return;
        ImGui::TextColored(mcla::ui::kColorTextDim, "%s", title);
        for (const br::ServerView* s : rows) ListRow(*s);
    }

    // Icon, name over what is going on there, ping at the right.
    void ListRow(const br::ServerView& s) {
        const bool icons = larecomp::cvar::GetFlagByName("server_browser_show_icons") != "false";
        const float line = ImGui::GetTextLineHeight();
        const float row_h = line * 2.0f + 12.0f;
        ImGui::PushID(s.address.c_str());
        const bool selected = selected_ == s.address;
        if (ImGui::Selectable("##row", selected, ImGuiSelectableFlags_None, ImVec2(0, row_h))) selected_ = s.address;
        if (ImGui::IsItemFocused()) selected_ = s.address;
        const ImVec2 low = ImGui::GetItemRectMin();
        const ImVec2 high = ImGui::GetItemRectMax();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        mcla::ui::DrawListRow(draw, low, high, selected);
        float x = low.x + 22.0f;  // past the cursor triangle
        const float side = row_h - 10.0f;
        if (icons) {
            if (mcla::ui::IconTexture* tex = Icon(s.address))
                draw->AddImage(tex->Ref(), ImVec2(x, low.y + 5.0f), ImVec2(x + side, low.y + 5.0f + side));
            x += side + 8.0f;
        }
        const float ping_x = high.x - PingWidth() - 6.0f;
        const std::string name = s.name.empty() ? s.address : s.name;
        draw->PushClipRect(ImVec2(x, low.y), ImVec2(ping_x - 6.0f, high.y), true);
        draw->AddText(ImVec2(x, low.y + 5.0f),
                      ImGui::GetColorU32(s.answered ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : mcla::ui::kColorTextDim),
                      name.c_str());
        std::string under;
        ImVec4 tint = mcla::ui::kColorTextDim;
        if (const char* label = online_version::Label(s.online_fit); *label) {
            under = label;
            tint = mcla::ui::kColorBad;
        } else if (s.answered) {
            under = Facts(s);
            if (!s.region.empty()) under = s.region + " - " + under;
            if (s.players) tint = mcla::ui::kColorCyan;
        } else {
            under = s.queried ? "Not answering" : "Asking...";
        }
        if (s.address == CurrentRelay())
            under = (larecomp::server_auto::Auto() ? "Auto - you are here - " : "You are here - ") + under;
        draw->AddText(ImVec2(x, low.y + 7.0f + line), ImGui::GetColorU32(tint), under.c_str());
        draw->PopClipRect();
        if (s.answered) Ping(ImVec2(ping_x, low.y + (row_h - line) * 0.5f), s.ping_ms);
        ImGui::PopID();
    }

    // The choice between the two official servers, above the list.
    void DrawAuto() {
        larecomp::server_auto::BrowserShown();
        bool on = larecomp::server_auto::Auto();
        if (ImGui::Checkbox("Automatic (closest)", &on)) larecomp::server_auto::SetAuto(on);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Play on the closer of the two official servers, US or Europe.\nPicking a server yourself turns this off.");
    }

    void DrawAddServer() {
        const float button = ButtonWidth("Add server");
        ImGui::SetNextItemWidth(-button - ImGui::GetStyle().ItemSpacing.x);
        const bool enter = ImGui::InputTextWithHint("##add", "Server address (host:port)", add_, sizeof(add_),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((ImGui::Button("Add server") || enter) && add_[0]) {
            auto favs = SplitList(larecomp::cvar::GetFlagByName("server_browser_servers"));
            std::string a = add_;
            a.erase(std::remove_if(a.begin(), a.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }),
                    a.end());
            if (a.find(':') == std::string::npos) a += ":31000";
            a = larecomp::server_alias::ShownAddress(a);
            for (std::string& f : favs) f = larecomp::server_alias::ShownAddress(f);
            if (std::find(favs.begin(), favs.end(), a) == favs.end()) favs.push_back(a);
            SaveString("server_browser_servers", JoinList(favs));
            add_[0] = 0;
            selected_ = a;
            client_.Refresh();
        }
    }

    const br::ServerView* Selected() const {
        for (const auto& s : snapshot_.servers)
            if (s.address == selected_) return &s;
        return nullptr;
    }

    void DrawDetails() {
        if (!larecomp::OnlineEnabled()) return;
        const br::ServerView* s = Selected();
        if (!s) {
            ImGui::Spacing();
            ImGui::TextDisabled("Pick a server on the left.");
            return;
        }
        DrawServerHeader(*s);
        if (!s->answered) {
            ImGui::Spacing();
            ImGui::TextWrapped("This server is not answering. It may be off, or the address is wrong.");
            DrawSavedToggle(*s);
            return;
        }
        ImGui::Spacing();
        // Play here even with nobody on: the game's own Quick Cruise / Quick
        // Match on this relay joins a session of that mode, or hosts one for
        // whoever comes next.
        const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        const float tall = ImGui::GetFrameHeight() * 1.35f;
        if (Primary("Cruise here", ImVec2(half, tall))) Act(*s, {s->address, 0, "", kCruise});
        ImGui::SameLine();
        if (Primary("Race here", ImVec2(half, tall))) Act(*s, {s->address, 0, "", kRace});
        ImGui::TextDisabled("Joins a session on this server, or starts one.");
        ImGui::Spacing();
        ImGui::Separator();
        DrawRooms(*s);
        ImGui::Spacing();
        ImGui::Separator();
        DrawSavedToggle(*s);
    }

    void DrawServerHeader(const br::ServerView& s) {
        if (larecomp::cvar::GetFlagByName("server_browser_show_icons") != "false") {
            if (mcla::ui::IconTexture* tex = Icon(s.address)) {
                ImGui::Image(tex->Ref(), ImVec2(64, 64));
                ImGui::SameLine();
            }
        }
        ImGui::BeginGroup();
        ImGui::PushFont(nullptr, mcla::ui::kBodySize);
        ImGui::TextColored(mcla::ui::kColorYellow, "%s", s.name.empty() ? s.address.c_str() : s.name.c_str());
        ImGui::PopFont();
        if (s.answered) {
            std::string facts = Facts(s);
            if (!s.region.empty()) facts += "  -  " + s.region;
            ImGui::TextUnformatted(facts.c_str());
            const ImVec2 at = ImGui::GetCursorScreenPos();
            Ping(at, s.ping_ms);
            ImGui::Dummy(ImVec2(PingWidth(), ImGui::GetTextLineHeight()));
            if (const char* label = online_version::Label(s.online_fit); *label) {
                ImGui::SameLine();
                ImGui::TextColored(mcla::ui::kColorBad, "%s", label);
            }
        }
        ImGui::EndGroup();
        if (!s.description.empty()) ImGui::TextWrapped("%s", s.description.c_str());
        if (!s.tags.empty()) ImGui::TextDisabled("%s", s.tags.c_str());
    }

    void DrawSavedToggle(const br::ServerView& s) {
        auto favs = SplitList(larecomp::cvar::GetFlagByName("server_browser_servers"));
        // A saved entry may spell the official server either way.
        for (std::string& f : favs) f = larecomp::server_alias::ShownAddress(f);
        const bool fav = std::find(favs.begin(), favs.end(), s.address) != favs.end();
        if (ImGui::Button(fav ? "Remove from my servers" : "Save to my servers")) {
            if (fav)
                favs.erase(std::remove(favs.begin(), favs.end(), s.address), favs.end());
            else
                favs.push_back(s.address);
            SaveString("server_browser_servers", JoinList(favs));
            client_.Refresh();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.address.c_str());
        ImGui::SameLine();
        bool icons = larecomp::cvar::GetFlagByName("server_browser_show_icons") != "false";
        if (ImGui::Checkbox("Icons", &icons))
            SaveSetting("server_browser_show_icons", icons ? "true" : "false", icons ? "true" : "false");
    }

    // What the host allows in the room's races.
    static void RoomRules(const std::vector<br::Prop>& props) {
        larecomp::race_rules::Rules rules;
        const bool known = std::any_of(props.begin(), props.end(), [&](const br::Prop& p) {
            return p.id == larecomp::race_rules::kRoomContext && larecomp::race_rules::FromRoomValue(p.value, &rules);
        });
        if (!known) {
            ImGui::TextDisabled("No race rules (older version)");
            return;
        }
        larecomp::race_rules::DrawRules(rules);
    }

    // Who to play with: one row each, the Join button where the eye ends.
    void DrawRooms(const br::ServerView& s) {
        ImGui::TextColored(mcla::ui::kColorTextDim, "OPEN ROOMS");
        if (s.legacy) {
            ImGui::TextWrapped("This server runs an older version and does not list its rooms.");
            return;
        }
        if (s.room_list.empty()) {
            ImGui::TextWrapped("Nobody is hosting right now. Press Cruise here or Race here to start.");
            return;
        }
        // Friends are known on the server the game is on: a nick is only theirs there.
        const auto view = s.address == CurrentRelay() ? larecomp::friends::GetView() : larecomp::friends::View{};
        for (const auto& r : s.room_list) {
            ImGui::PushID(int(r.host_vip));
            const bool friends_room = std::any_of(view.friends.begin(), view.friends.end(),
                                                  [&](const auto& p) { return p.nick == r.gamertag; });
            const auto props = br::DescribeProps(r.props);
            std::string mode, extra;
            for (const auto& p : props) {
                if (p.name == "GameMode") mode = p.value == "Single" ? "Race session" : p.value;
                else if (p.name == "GameStyle" && p.value != "StyleNone") mode += (mode.empty() ? "" : " / ") + p.value;
                else if (p.name == "EventStatus") extra = p.value;
            }
            std::string under = std::to_string(r.cur_players) + "/" + std::to_string(r.max_players) + " players";
            if (!mode.empty()) under += "  -  " + mode;
            if (!extra.empty()) under += "  -  " + extra;
            if (!r.active) under += "  -  idle";
            const bool full = r.max_players > 0 && r.cur_players >= r.max_players;
            const char* action = full ? "Full" : "Join";
            const float top = ImGui::GetCursorPosY();
            const float right = ImGui::GetContentRegionMax().x;
            const float button = ButtonWidth("Join") + 16.0f;
            const float line = ImGui::GetTextLineHeight();
            const float row_h = line * 3.0f + ImGui::GetStyle().ItemSpacing.y * 2.0f;
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const float ping_x = origin.x + ImGui::GetContentRegionAvail().x - button - PingWidth() - 12.0f;
            ImGui::BeginGroup();
            ImGui::PushClipRect(origin, ImVec2(ping_x - 6.0f, origin.y + row_h), true);
            ImGui::TextUnformatted(r.gamertag.empty() ? VipText(r.host_vip).c_str() : r.gamertag.c_str());
            if (friends_room) {
                ImGui::SameLine();
                ImGui::TextColored(mcla::ui::kColorCyan, "friend");
            }
            ImGui::TextDisabled("%s", under.c_str());
            RoomRules(r.props);
            ImGui::PopClipRect();
            ImGui::EndGroup();
            if (ImGui::IsItemHovered()) {  // the row cuts long lines
                ImGui::BeginTooltip();
                if (!r.name.empty() && r.name != r.gamertag) ImGui::TextUnformatted(r.name.c_str());
                ImGui::TextUnformatted(under.c_str());
                RoomRules(r.props);
                ImGui::EndTooltip();
            }
            const int est = (s.ping_ms >= 0 && r.host_rtt_ms >= 0) ? s.ping_ms + r.host_rtt_ms : -1;
            Ping(ImVec2(ping_x, origin.y + (row_h - line) * 0.5f), est);
            ImGui::SetCursorPos(ImVec2(right - button, top + (row_h - ImGui::GetFrameHeight()) * 0.5f));
            ImGui::BeginDisabled(full);
            if (full ? ImGui::Button(action, ImVec2(button, 0)) : Primary(action, ImVec2(button, 0)))
                Act(s, {s.address, r.host_vip, "", kRoom});
            ImGui::EndDisabled();
            ImGui::SetCursorPosY(top + row_h + ImGui::GetStyle().ItemSpacing.y);
            ImGui::Separator();
            ImGui::PopID();
        }
    }

    // Everything that joins goes through here: a server with mods first gets
    // its mods checked (and, when some are missing, the mods pop-up).
    void Act(const br::ServerView& s, Pending action) {
        if (!CheckRelayVersion(s)) return;
        action.address = s.address;
        const bool has_mods = s.http_port && (s.mods_required + s.mods_optional) > 0;
        if (has_mods && checked_mods_ != s.address + "#" + std::to_string(s.mods_crc)) {
            mods_action_ = action;
            mods_server_ = s;
            mods_check_ = {};
            mods_checking_ = true;
            mods_download_.reset();
            mods_selected_.clear();
            open_mods_ = true;
            auto result = std::make_shared<ModsResult>();
            CancelModsCheck();
            mods_result_ = result;
            const std::string host = s.host;
            const uint16_t port = s.http_port;
            std::thread([result, host, port] {
                result->check = br::CheckServerMods(host, port, true, false, {}, &result->cancel);
                result->done.store(true);
            }).detach();
            return;
        }
        Execute(s, action);
    }

    void Execute(const br::ServerView& s, const Pending& action) {
        if (action.kind != kRoom) {
            PlayOnServer(s, action.kind == kCruise);
            return;
        }
        for (const auto& r : s.room_list)
            if (r.host_vip == action.vip) Join(s, r);
    }

    // The server the join has to move to first, empty when the game is on it.
    std::string RelayFor(const br::ServerView& s) {
        if (s.address == CurrentRelay() && !larecomp::cvar::GetFlagByName("mcla_online_server").empty()) {
            // Going online may first move to the other official server, so the room's is still named.
            std::string host;
            uint16_t port = 0;
            br::SplitHostPort(s.address, host, port);
            if (SystemLinkOnlineConnected() || !larecomp::server_auto::OfficialSide(host, port)) return {};
        }
        return s.address;
    }

    void Join(const br::ServerView& s, const br::RoomView& r) {
        if (!larecomp::OnlineEnabled()) return;
        bool cruise = false, lan = true;
        br::ClassifyRoom(r.props, &cruise, &lan);
        const std::string label = (r.gamertag.empty() ? VipText(r.host_vip) : r.gamertag) + " @ " +
                                  (s.name.empty() ? s.address : s.name);
        br::JoinRequest req;
        req.relay = RelayFor(s);
        req.host_vip = r.host_vip;
        req.cruise = cruise;
        req.lan = lan;
        req.label = label;
        // The relay puts this host first in the list the game's Live search gets.
        const std::string host = s.host;
        const uint16_t port = s.port;
        const uint32_t vip = r.host_vip;
        std::thread([host, port, vip] {
            if (larecomp::OnlineEnabled()) br::SendTargetHint(host, port, vip, 800);
        }).detach();
        br::RequestJoin(req);
        Close_();
    }

    void PlayOnServer(const br::ServerView& s, bool cruise) {
        const std::string label = s.name.empty() ? s.address : s.name;
        br::JoinRequest req;
        req.relay = RelayFor(s);
        req.any_room = true;
        req.cruise = cruise;
        req.lan = true;  // System Link: the path the relay has carried longest
        req.label = label;
        br::RequestJoin(req);
        Close_();
    }

    // Ends the retries of a check nobody is waiting for any more.
    void CancelModsCheck() {
        if (mods_result_) mods_result_->cancel.store(true);
    }

    void DrawModsPopup() {
        if (open_mods_) {
            ImGui::OpenPopup("Server mods");
            open_mods_ = false;
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(520, 0), ImVec2(900, 640));
        if (!ImGui::BeginPopupModal("Server mods", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        const std::string server = mods_server_.name.empty() ? mods_server_.address : mods_server_.name;

        if (mods_checking_) {
            if (mods_result_ && mods_result_->done.load()) {
                mods_check_ = mods_result_->check;
                mods_checking_ = false;
                for (const auto& m : mods_check_.mods)
                    if (!m.required) mods_selected_[m.name] = m.state != br::ModState::kInstalled;
                if (mods_check_.AllReady()) {
                    // Everything here already: straight on.
                    checked_mods_ = mods_server_.address + "#" + std::to_string(mods_server_.mods_crc);
                    ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                    Execute(mods_server_, mods_action_);
                    return;
                }
            } else {
                ImGui::Text("Checking the mods of %s...", server.c_str());
                if (ImGui::Button("Cancel")) {
                    CancelModsCheck();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
                return;
            }
        }

        if (!mods_check_.ok) {
            ImGui::TextColored(mcla::ui::kColorBad, "Could not read the mods of %s:", server.c_str());
            ImGui::TextWrapped("%s", mods_check_.error.c_str());
            if (ImGui::Button("Join anyway")) {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
                Execute(mods_server_, mods_action_);
                return;
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }

        if (mods_download_) {
            const auto p = mods_download_->Get();
            ImGui::Text("Downloading the mods of %s", server.c_str());
            const float frac = p.total ? float(double(p.done) / double(p.total)) : 1.0f;
            const std::string label = br::FormatBytes(p.done) + " / " + br::FormatBytes(p.total);
            ImGui::ProgressBar(frac, ImVec2(480, 0), label.c_str());
            ImGui::TextDisabled("%s", p.waiting && !p.finished ? "The server is busy, waiting for it..." :
                                     p.retrying && !p.finished ? "Connection lost, trying again..." : p.current.c_str());
            if (p.finished && p.failed) {
                ImGui::TextColored(mcla::ui::kColorBad, "Download failed: %s", p.error.c_str());
                if (ImGui::Button("Close")) {
                    mods_download_.reset();
                    ImGui::CloseCurrentPopup();
                }
            } else if (p.finished) {
                ImGui::TextColored(mcla::ui::kColorGood, "Done. The game restarts to load them.");
                if (!CheckRelayVersion(mods_server_)) {
                    mods_download_.reset();
                    ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                    return;
                }
                // After the restart: this server, and what was asked for on it.
                if (mods_server_.address != CurrentRelay() || larecomp::cvar::GetFlagByName("mcla_online_server").empty())
                    SaveString("mcla_online_server", mods_server_.address);
                SaveSetting("mcla_online_enable", "true", "true");
                Pending next = mods_action_;
                next.label = server;
                SaveString("server_browser_pending", PendingText(next));
                mods_download_.reset();
                ImGui::CloseCurrentPopup();
                RestartGame();
            } else if (ImGui::Button("Cancel download")) {
                mods_download_->Cancel();
            }
            ImGui::EndPopup();
            return;
        }

        ImGui::Text("%s plays with these mods:", server.c_str());
        ImGui::Spacing();
        uint64_t to_get = 0;
        if (ImGui::BeginTable("##mods", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                               ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("Mod", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("");
            ImGui::TableSetupColumn("Here");
            ImGui::TableSetupColumn("Download");
            ImGui::TableHeadersRow();
            for (const auto& m : mods_check_.mods) {
                ImGui::PushID(m.name.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const bool installed = m.state == br::ModState::kInstalled;
                if (!m.required && !installed) {
                    bool on = mods_selected_[m.name];
                    if (ImGui::Checkbox(m.name.c_str(), &on)) mods_selected_[m.name] = on;
                } else {
                    ImGui::Text("%s", m.name.c_str());
                }
                if (!m.info.version.empty() || !m.info.author.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s%s%s", m.info.version.empty() ? "" : ("v" + m.info.version).c_str(),
                                        m.info.author.empty() ? "" : "  by ", m.info.author.c_str());
                }
                ImGui::TableNextColumn();
                if (m.required)
                    ImGui::TextColored(mcla::ui::kColorWarn, "required");
                else
                    ImGui::TextDisabled("optional");
                ImGui::TableNextColumn();
                if (installed)
                    ImGui::TextColored(mcla::ui::kColorGood, "installed");
                else if (m.state == br::ModState::kOutdated)
                    ImGui::TextColored(mcla::ui::kColorWarn, "other version");
                else
                    ImGui::TextColored(mcla::ui::kColorBad, "missing");
                ImGui::TableNextColumn();
                if (!installed) {
                    ImGui::Text("%s", br::FormatBytes(m.need_bytes).c_str());
                    if (m.required || mods_selected_[m.name]) to_get += m.need_bytes;
                } else {
                    ImGui::TextDisabled("-");
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 500);
        ImGui::TextDisabled("Mods come from the server's owner. Only download from servers you trust: "
                            "they are files the game will load. A mod being replaced is kept as models/.old_<mod>.");
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        const bool required_ok = mods_check_.RequiredReady();
        if (to_get > 0 && larecomp::mods::Enabled(larecomp::mods::Route::kBrowser,
                                                  larecomp::mods::WithoutMods())) {
            const std::string label = "Download " + br::FormatBytes(to_get) + " and restart";
            if (ImGui::Button(label.c_str())) {
                std::vector<br::ServerMod> want;
                for (const auto& m : mods_check_.mods)
                    if (m.state != br::ModState::kInstalled && (m.required || mods_selected_[m.name])) want.push_back(m);
                LARECOMP_APP_INFO("[browser] downloading {} mod(s), {}, from {}", want.size(), br::FormatBytes(to_get),
                                  mods_server_.address);
                mods_download_ = std::make_unique<br::ModDownload>(mods_server_.host, mods_server_.http_port, want);
            }
            ImGui::SameLine();
        }
        if (required_ok) {
            if (ImGui::Button(to_get > 0 ? "Join without them" : "Join")) {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
                Execute(mods_server_, mods_action_);
                return;
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void RestartGame() {
        auto* ui = ui_;
        mcla::RequestGameRestart(*ui, [ui] {
            ui->ShowMessage(rex::MessageType::kError, "LARecomp",
                            "Could not restart the game. Close and reopen it to use your changes.");
        });
    }

    // After the restart a mods download asked for: what was wanted before it.
    void DrawRejoin() {
        const char* what = pending_.kind == kCruise ? "Cruise on " : pending_.kind == kRace ? "Race on " : "Join ";
        if (Primary((what + pending_.label).c_str())) {
            for (const auto& s : snapshot_.servers) {
                if (s.address != pending_.address) continue;
                if (pending_.kind != kRoom) Act(s, pending_);
                for (const auto& r : s.room_list)
                    if (pending_.kind == kRoom && r.host_vip == pending_.vip) Act(s, pending_);
            }
            pending_ = Pending{};
        }
    }

    // While a join is under way the window is closed; this strip says how it goes.
    void DrawJoinStrip(ImGuiIO& io) {
        const br::JoinStatus st = br::GetJoinStatus();
        if (st.text.empty()) return;
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 16.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;
        const bool failed = st.phase == br::JoinPhase::kFailed;
        if (mcla::ui::BeginPanel("##larecomp_browser_join", failed ? "JOIN FAILED" : "JOINING",
                                 failed ? mcla::ui::PanelIcon::kAlert : mcla::ui::PanelIcon::kInfo, flags, {},
                                 25.0f)) {
            ImGui::TextColored(failed ? mcla::ui::kColorBad : mcla::ui::kColorTextWhite, "%s", st.text.c_str());
        }
        mcla::ui::EndPanel();
        if (st.phase == br::JoinPhase::kFailed) {
            if (failed_since_ == Clock::time_point{}) failed_since_ = Clock::now();
            if (Clock::now() - failed_since_ > std::chrono::seconds(6)) {
                br::CancelJoin();
                failed_since_ = {};
            }
        } else {
            failed_since_ = {};
        }
    }

    rex::ui::IUISystem* ui_;
    mcla::ui::InputBlock pad_block_;
    br::Client client_;
    br::Snapshot snapshot_;
    std::map<std::string, std::unique_ptr<mcla::ui::IconTexture>> icons_;
    std::string selected_;
    std::string version_notice_;
    char search_[64] = {};
    char add_[96] = {};
    bool hide_empty_ = false;
    int sort_ = 0;
    bool first_frame_ = false;
    // The mods pop-up.
    bool open_mods_ = false;
    bool mods_checking_ = false;
    Pending mods_action_;
    br::ServerView mods_server_;
    br::ModCheck mods_check_;
    struct ModsResult {
        std::atomic<bool> done{false};
        std::atomic<bool> cancel{false};
        br::ModCheck check;
    };
    std::shared_ptr<ModsResult> mods_result_;
    std::map<std::string, bool> mods_selected_;  // optional mods ticked
    std::unique_ptr<br::ModDownload> mods_download_;
    std::string checked_mods_;  // address#crc whose mods are all fine here
    Pending pending_;
    Clock::time_point pending_until_{};
    bool pending_opened_ = false;
    bool shown_at_start_ = false;
    Clock::time_point failed_since_{};
};

}  // namespace

void StartServerBrowser(rex::ui::IUISystem& ui, rex::hid::IInputSystem*) {
    if (g_dialog) return;
    // The UI system owns the dialogs; they are always in its list and draw nothing while closed (as on 0.10).
    ui.AddDialog(std::make_unique<BrowserDialog>(ui));
    StartModBrowser(ui);
    // 0.10 replaced the input system's "active" callback here (the game reads input unless an overlay has the mouse,
    // and nothing while a browser is open). 0.11's UI system keeps the game's keyboard and mouse from an overlay that
    // wants them (SetInputCaptured); the rest is ours: the pads through InputBlock above, the keyboard and mouse
    // listeners of LARecomp through ServerBrowserCapturesInput (keyboard_native.cpp, mouse_look.cpp).
}

void ServerBrowserKeyPressed() {
    if (g_dialog) g_dialog->Toggle();
}

void ServerBrowserOpen() { g_open_asked.store(true); }

bool ServerBrowserCapturesInput() {
    return g_open.load(std::memory_order_relaxed) || ModBrowserCapturesInput() || IdentityCapturesInput() ||
           FriendsCapturesInput() || VehicleRenameCapturesInput() || ChatCapturesInput() ||
           larecomp::wheel::SetupIsOpen() ||
           vote_kick::RoomCapturesInput();
}

bool ServerBrowserWindowOpen() {
    return g_open.load(std::memory_order_relaxed) || vote_kick::RoomCapturesInput();
}

bool FeedBrowserGamepad(ImGuiIO& io, bool* b_pressed) { return FeedGamepad(io, b_pressed); }

void ReleaseBrowserGamepad() {
    mcla::ui::ReleaseOverlayPads();
    // The input state compares the next reading with a pad at rest, not with the last one of this dialog.
    larecomp::input::NoteOverlayPad(false, 0, 0.0f, 0.0f, 0.0f, 0.0f);
}

}  // namespace larecomp

// SPDX-License-Identifier: GPL-3.0-only
#include "friends_ui.h"

#include <chrono>
#include <cfloat>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include "../../modloader/texture.h"
#include <vector>
#include <memory>
#include <string>

#include <imgui.h>

#include <rex/ui/ui_system.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "../../modloader/modsbrowser/mod_browser_ui.h"
#include "friends.h"
#include "../known_players.h"
#include "../local_date.h"
#include "../protocol/identity_protocol.h"
#include "picture_cache.h"
#include "picture.h"
#include "mc_engine/ui/hub.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"

namespace larecomp {

namespace {

namespace fr = larecomp::friends;

constexpr float kTextSize = 18.0f;
constexpr float kWidth = 620.0f;

std::atomic<bool> g_open{false};
std::atomic<bool> g_open_asked{false};
std::atomic<uint64_t> g_card_asked{0};  // XUID

std::string ClipboardText() {
    std::string out;
#ifdef _WIN32
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE data = GetClipboardData(CF_TEXT)) {
        if (const char* text = static_cast<const char*>(GlobalLock(data))) {
            out.assign(text, strnlen(text, 64));
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
#else
    if (const char* text = ImGui::GetClipboardText()) out = text;
#endif
    return out;
}

void SetClipboard(const std::string& text) {
#ifdef _WIN32
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1)) {
        std::memcpy(GlobalLock(mem), text.c_str(), text.size() + 1);
        GlobalUnlock(mem);
        SetClipboardData(CF_TEXT, mem);
    }
    CloseClipboard();
#else
    ImGui::SetClipboardText(text.c_str());
#endif
}

std::string Ago(int64_t when) {
    const int64_t s = std::max<int64_t>(0, int64_t(std::time(nullptr)) - when);
    if (s < 3600) return "just now";
    if (s < 24 * 3600) return std::to_string(s / 3600) + " h ago";
    return std::to_string(s / (24 * 3600)) + " days ago";
}

class FriendsDialog;
FriendsDialog* g_dialog = nullptr;

class FriendsDialog final : public mcla::ui::PanelDialog {
public:
    explicit FriendsDialog(rex::ui::IUISystem& ui) : ui_(&ui) {
        g_dialog = this;
        hub::Register(hub::kFriends, {[] { if (g_dialog && !g_open.load()) g_dialog->Toggle(); },
                                      [] { if (g_dialog) g_dialog->Close_(); },
                                      [] { return g_open.load(); }});
    }
    ~FriendsDialog() override {
        g_dialog = nullptr;
        pad_block_.Set(false);
    }

    void Toggle() {
        if (g_open.load()) {
            Close_();
            return;
        }
        g_open.store(true);
        pad_block_.Set(true);
        first_frame_ = true;
        tab_ = Tab::kFriends;
        Go(Page::kTabs);
        seen_reply_ = fr::GetView().replies;
        said_.clear();
    }

    void DrawProfileCard() {
        view_ = fr::GetView();
        // The description as saved, until the player types over it.
        if (view_.about != about_seen_) {
            about_seen_ = view_.about;
            std::snprintf(about_, sizeof(about_), "%s", view_.about.c_str());
        }
        DrawOwnCard();
        if (!said_.empty()) Dim(said_);
    }

protected:
    void OnDraw(ImGuiIO& io) override {
        if (!g_open.load()) view_ = {};
        // Keep the texture registered until the renderer has released its copy.
        std::erase_if(retiring_, [](const auto& icon) {
            return icon->Ref()._TexData->Status == ImTextureStatus_Destroyed;
        });
        textures_.Trim(ImGui::GetFrameCount() - 1, [this](auto icon) {
            auto* data = icon->Ref()._TexData;
            data->WantDestroyNextFrame = true;
            data->SetStatus(ImTextureStatus_WantDestroy);
            retiring_.push_back(std::move(icon));
        });
        const uint64_t card = g_card_asked.exchange(0);
        if ((g_open_asked.exchange(false) || card) && !g_open.load()) hub::Show(hub::kFriends);
        // Requests waiting are counted on the tab, whichever tab is up.
        if (hub::OpenTab() >= 0) hub::Get().badge = int(fr::GetView().incoming.size());
        if (!g_open.load()) return;
        view_ = fr::GetView();
        if (view_.replies != seen_reply_) {
            seen_reply_ = view_.replies;
            said_ = view_.reply;
        }
        if (card) OpenCard(card);

        bool b_pressed = false;
        const bool pad = FeedBrowserGamepad(io, &b_pressed);
        if (pad) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;

        hub::PlaceWindow(io);
        const bool sub_page = page_ != Page::kTabs;
        const mcla::ui::Prompt prompts[] = {
            {sub_page && !from_game_ ? "BACK" : "CLOSE", mcla::ui::CloseKeyLabel("friends window"), mcla::ui::kPromptBack}};
        ImGui::PushFont(nullptr, kTextSize);
        const bool panel = mcla::ui::BeginPanel(hub::kWindowId, hub::kTitle, mcla::ui::PanelIcon::kInfo,
                                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                                    ImGuiWindowFlags_NoScrollWithMouse,
                                                prompts);
        if (panel) hub::TabStrip(hub::kFriends);
        const float body_h = panel ? ImGui::GetContentRegionAvail().y - mcla::ui::PanelBottomReserve() : 0.0f;
        const bool body = panel && hub::BeginColumn("##friends_body", 720.0f, body_h);
        if (body) {
            if (first_frame_) {
                ImGui::SetWindowFocus();
                first_frame_ = false;
            }
            DrawPage();
        }
        if (panel) ImGui::EndChild();
        const bool close_clicked = mcla::ui::EndPanel() == 0;
        ImGui::PopFont();

        const bool typing = ImGui::GetIO().WantTextInput;
        if (hub::CloseKeyPressed()) {
            Close_();
        } else if (close_clicked || ((b_pressed || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) && !typing)) {
            // A card the game opened closes back to the game.
            if (sub_page && !from_game_)
                Go(Page::kTabs);
            else
                Close_();
        } else {
            hub::Apply();
        }
    }

private:
    enum class Tab { kFriends, kRequests, kRecent, kAdd, kPrivacy };
    enum class Page { kTabs, kPlayer, kBlocked, kCard };

    enum class Who { kSelf, kFriend, kIncoming, kSent, kRecent, kBlocked, kUnknown };

    void OpenCard(uint64_t xuid) {
        card_xuid_ = xuid;
        from_game_ = true;
        said_.clear();
        Go(Page::kCard);
        const fr::Person* p = nullptr;
        const Who who = Find(xuid, p);
        if (who == Who::kFriend) fr::RequestProfile(p->id);
        if (who == Who::kSelf) std::snprintf(about_, sizeof(about_), "%s", view_.about.c_str());
    }

    Who Find(uint64_t xuid, const fr::Person*& out) const {
        if (xuid == view_.self.xuid) {
            out = &view_.self;
            return Who::kSelf;
        }
        const std::pair<const std::vector<fr::Person>*, Who> lists[] = {{&view_.friends, Who::kFriend},
                                                                       {&view_.incoming, Who::kIncoming},
                                                                       {&view_.sent, Who::kSent},
                                                                       {&view_.blocked, Who::kBlocked},
                                                                       {&view_.recent, Who::kRecent}};
        for (const auto& [people, who] : lists)
            for (const fr::Person& p : *people)
                if (p.xuid == xuid) {
                    out = &p;
                    return who;
                }
        // Rate My Ride and the leaderboards number their players in their own way: look for the name that came
        // with the number. A guest's name is checked by nobody, so it stands for no one.
        larecomp::online::KnownPlayer known;
        if (!larecomp::online::FindKnownPlayer(xuid, known)) return Who::kUnknown;
        const std::string nick = identity::NormalizeNick(known.name);
        if (nick.empty()) return Who::kUnknown;
        if (nick == identity::NormalizeNick(view_.self.nick)) {
            out = &view_.self;
            return Who::kSelf;
        }
        for (const auto& [people, who] : lists)
            for (const fr::Person& p : *people)
                if (!p.guest && nick == identity::NormalizeNick(p.nick)) {
                    out = &p;
                    return who;
                }
        return Who::kUnknown;
    }

    // The picture, or the name's first letter where it would be.
    bool Avatar(const std::shared_ptr<const fr::Picture>& picture, const std::string& nick, float side) {
        const ImVec2 low = ImGui::GetCursorScreenPos();
        const ImVec2 high(low.x + side, low.y + side);
        ImGui::Dummy(ImVec2(side, side));
        if (!ImGui::IsItemVisible()) return false;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (picture) {
            auto& tex = textures_.Use(picture, ImGui::GetFrameCount());
            if (!tex) {
                std::vector<uint8_t> rgba(fr::kPictureSide * fr::kPictureSide * 4);
                for (size_t i = 0; i < fr::kPictureSide * fr::kPictureSide; ++i) {
                    const unsigned v = picture->rgb565[i * 2] | picture->rgb565[i * 2 + 1] << 8;
                    rgba[i * 4] = uint8_t((v >> 11) * 255 / 31);
                    rgba[i * 4 + 1] = uint8_t((v >> 5 & 63) * 255 / 63);
                    rgba[i * 4 + 2] = uint8_t((v & 31) * 255 / 31);
                    rgba[i * 4 + 3] = 255;
                }
                tex = mcla::ui::IconTexture::Create(int(fr::kPictureSide), int(fr::kPictureSide), rgba.data());
            }
            if (tex) {
                draw->AddImage(tex->Ref(), low, high);
                return tex->Ref()._TexData->Status == ImTextureStatus_OK;
            }
        }
        draw->AddRectFilled(low, high, ImGui::GetColorU32(ImGuiCol_FrameBg), 6.0f);
        const char first[2] = {nick.empty() ? '?' : nick[0], 0};
        ImGui::PushFont(nullptr, side * 0.5f);
        const ImVec2 glyph = ImGui::CalcTextSize(first);
        draw->AddText(ImVec2(low.x + (side - glyph.x) * 0.5f, low.y + (side - glyph.y) * 0.5f),
                      ImGui::GetColorU32(ImGuiCol_Text), first);
        ImGui::PopFont();
        return false;
    }

    std::shared_ptr<const fr::Picture> PictureOf(const fr::Id& id) const {
        fr::WantPicture(id);
        const auto it = view_.pictures.find(id);
        return it == view_.pictures.end() ? nullptr : it->second;
    }

    void CardHead(const std::string& nick, const std::string& under, const std::shared_ptr<const fr::Picture>& picture = nullptr) {
        Avatar(picture, nick, 72.0f);
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::PushFont(nullptr, kTextSize * 1.3f);
        ImGui::TextUnformatted(nick.c_str());
        ImGui::PopFont();
        Dim(under);
        ImGui::EndGroup();
        ImGui::Separator();
    }

    static void Field(const char* label, const std::string& value) {
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
        const std::string shown = value.empty() ? "-" : value;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
                                      ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(shown.c_str()).x));
        ImGui::TextColored(mcla::ui::kColorCyan, "%s", shown.c_str());
    }

    void ChoosePicture() try {
        rex::ui::FileDialogConfig config;
        config.mode = rex::ui::FileDialogConfig::Mode::kOpenFile;
        config.title = "Choose picture";
        config.filters = {{"Pictures", "png;jpg;jpeg;bmp"}};
        const auto chosen = ui_->ShowFileDialog(config);
        if (!chosen) {
            said_ = "Could not open the picture chooser.";
            return;
        }
        if (chosen->empty()) return;
        std::ifstream in(chosen->front(), std::ios::binary | std::ios::ate);
        const auto size = in.tellg();
        in.seekg(0);
        std::vector<uint8_t> file;
        if (!fr::ReadPicture(in, size, file)) {
            said_ = "Could not read that picture. Choose a file up to 16 MiB.";
            return;
        }
        int w = 0, h = 0;
        if (!mc::modloader::ImageDimensions(file.data(), file.size(), w, h) || !fr::PictureFits(w, h)) {
            said_ = "Choose a valid picture up to 16 megapixels and 8192 pixels per side.";
            return;
        }
        const auto rgba = mc::modloader::DecodeImageRGBA(file.data(), file.size(), w, h);
        if (rgba.empty()) {
            said_ = "Could not decode that picture.";
            return;
        }
        preview_ = std::make_shared<fr::Picture>(fr::MakePicture(rgba, w, h));
        said_.clear();
    } catch (const std::bad_alloc&) {
        said_ = "Not enough memory to load that picture.";
    }

    void DrawOwnCard() {
        if (view_.picture_changes != seen_picture_) {
            seen_picture_ = view_.picture_changes;
            said_ = view_.picture_message;
        }
        CardHead(view_.self.nick, "You", view_.own_picture);
        ImGui::TextWrapped("Your server shares this picture and card with friends who also have you as a friend.");
        if (preview_) {
            const bool shown = Avatar(preview_, "", float(fr::kPictureSide));
            ImGui::SameLine();
            ImGui::BeginDisabled(!shown);
            if (ImGui::Button("Share picture")) {
                fr::SetPicture(std::move(preview_->rgb565));
                preview_.reset();
                said_ = "Saving picture...";
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) preview_.reset();
        } else {
            if (ImGui::Button("Choose picture...")) ChoosePicture();
            if (view_.own_picture) {
                ImGui::SameLine();
                if (ImGui::Button("Remove picture")) fr::SetPicture({}), said_ = "Removing picture...";
            }
        }
        Section("ABOUT YOU");
        ImGui::SetNextItemWidth(-ButtonWidth("Save") - ImGui::GetStyle().ItemSpacing.x);
        const bool enter = ImGui::InputTextWithHint("##about", "friends read this", about_, sizeof(about_),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Save") || enter) {
            fr::SetAbout(about_);
            said_ = fr::CleanText(about_, fr::kAboutSize - 1).empty() && about_[0] ? "Links are not allowed."
                                                                                : "Saved.";
        }
        Field("Favorite car", view_.favorite_car);
        if (!view_.driving.empty() && ImGui::Button(("Use " + view_.driving).c_str())) fr::SetFavoriteCar(view_.driving);
        if (!view_.favorite_car.empty()) {
            if (!view_.driving.empty()) ImGui::SameLine();
            if (ImGui::Button("Clear car")) fr::SetFavoriteCar({});
        }
        ImGui::Separator();
        Field("Friend code", view_.code);
        if (!view_.code.empty() && ImGui::Button("Copy")) SetClipboard(view_.code), said_ = "Code copied.";
    }

    void DrawCard() {
        const fr::Person* found = nullptr;
        const Who who = Find(card_xuid_, found);
        if (who == Who::kSelf) {
            DrawOwnCard();
            return;
        }
        larecomp::online::KnownPlayer known;
        if (who == Who::kUnknown && larecomp::online::FindKnownPlayer(card_xuid_, known)) {
            CardHead(known.name, "Not in your lists");
            if (known.ratings) {
                char rating[48];
                std::snprintf(rating, sizeof(rating), "%.1f from %u rating%s", known.average, known.ratings,
                              known.ratings == 1 ? "" : "s");
                Field("Rate My Ride", rating);
            }
            Dim("To add this player, ask for their friend code.");
            return;
        }
        if (who == Who::kUnknown) {
            CardHead("Unknown player", "Not in your lists");
            Dim("Nothing is known about this player. Both need a server with friends.");
            return;
        }
        const fr::Person p = *found;
        if (who == Who::kFriend) {
            CardHead(p.nick, Where(p), PictureOf(p.id));
            const bool here = view_.card_id == p.id && view_.card_known;
            if (here && !view_.card_about.empty()) ImGui::TextWrapped("\"%s\"", view_.card_about.c_str());
            Field("Favorite car", here ? view_.card_car : std::string());
            if (!here) Dim("The profile shows while your friend is online.");
            if (p.since) Field("Friends since", Date(p.since));
            ImGui::Separator();
            if (p.flags & (fr::kRoomOpen | fr::kInvited)) {
                if (Primary("Join")) Join(p.id);
                ImGui::SameLine();
            }
            if (p.flags & fr::kOnline) {
                if (ImGui::Button("Invite")) fr::Do("invite", p.id);
                ImGui::SameLine();
            }
            if (ImGui::Button("Options")) {
                picked_ = p.id;
                from_game_ = false;
                Go(Page::kPlayer);
            }
        } else if (who == Who::kIncoming) {
            CardHead(p.nick, "Wants to be your friend");
            if (Primary("Accept")) fr::Do("accept", p.id);
            ImGui::SameLine();
            if (ImGui::Button("Decline")) fr::Do("decline", p.id);
            ImGui::SameLine();
            if (ImGui::Button("Block")) fr::Do("block", p.id);
        } else if (who == Who::kSent) {
            CardHead(p.nick, "Friend request sent");
            if (ImGui::Button("Cancel request")) fr::Do("remove", p.id);
        } else if (who == Who::kBlocked) {
            CardHead(p.nick, "Blocked");
            if (ImGui::Button("Unblock")) fr::Do("unblock", p.id);
        } else if (p.guest) {
            CardHead(p.nick, "Guest - cannot be added");
        } else {
            CardHead(p.nick, "Not your friend");
            if (Primary("Add friend")) fr::Do("add", p.id);
            ImGui::SameLine();
            if (ImGui::Button("Block")) fr::Do("block", p.id);
        }
    }

    static std::string Date(int64_t when) { return larecomp::online::LocalDate(when, "%d %b %Y"); }

    void Go(Page page) {
        page_ = page;
        confirm_ = 0;
    }

    static void Dim(const std::string& text) {
        ImGui::PushStyleColor(ImGuiCol_Text, mcla::ui::kColorTextDim);
        ImGui::TextWrapped("%s", text.c_str());
        ImGui::PopStyleColor();
    }

    static void Section(const char* text) { ImGui::TextColored(mcla::ui::kColorYellow, "%s", text); }

    static float ButtonWidth(const char* label) {
        return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    }

    // Yellow: the thing a row is most likely opened for.
    static bool Primary(const char* label) {
        ImGui::PushStyleColor(ImGuiCol_Button, mcla::ui::kColorYellow);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.96f, 0.35f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.75f, 0.0f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.05f, 1.0f));
        const bool pressed = ImGui::Button(label);
        ImGui::PopStyleColor(4);
        return pressed;
    }

    struct RowButton {
        const char* label;
        bool primary;
    };

    // Name and one line under it on the left, buttons on the right. Returns the
    // pressed button, or -1.
    int Row(const fr::Person& p, const std::string& under, std::initializer_list<RowButton> buttons) {
        ImGui::PushID(fr::List::Hex(p.id).c_str());
        const ImGuiStyle& style = ImGui::GetStyle();
        const float top = ImGui::GetCursorPosY();
        const bool friend_row = std::any_of(view_.friends.begin(), view_.friends.end(),
                                            [&](const fr::Person& f) { return f.id == p.id; });
        Avatar(friend_row ? PictureOf(p.id) : nullptr, p.nick, ImGui::GetTextLineHeight() * 2.0f + style.ItemSpacing.y);
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::Text("%s%s", p.favorite ? "* " : "", p.nick.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text,
                              p.flags & fr::kOnline ? mcla::ui::kColorCyan : mcla::ui::kColorTextDim);
        ImGui::TextUnformatted(under.c_str());
        ImGui::PopStyleColor();
        ImGui::EndGroup();
        const float row_h = ImGui::GetItemRectSize().y;
        float width = 0.0f;
        for (const RowButton& b : buttons) width += ButtonWidth(b.label) + style.ItemSpacing.x;
        if (buttons.size())
            ImGui::SetCursorPos(ImVec2(ImGui::GetContentRegionMax().x - width + style.ItemSpacing.x,
                                       top + (row_h - ImGui::GetFrameHeight()) * 0.5f));
        int pressed = -1, i = 0;
        for (const RowButton& b : buttons) {
            if (i) ImGui::SameLine();
            if (b.primary ? Primary(b.label) : ImGui::Button(b.label)) pressed = i;
            ++i;
        }
        ImGui::SetCursorPosY(top + row_h + style.ItemSpacing.y);
        ImGui::Separator();
        ImGui::PopID();
        return pressed;
    }

    // A full width row with its value at the right. The text is drawn over the
    // button: moving the cursor back onto it trips ImGui's boundary check.
    static bool Option(const char* label, const std::string& value) {
        const bool pressed = ImGui::Button((std::string("##") + label).c_str(), ImVec2(-1.0f, 0.0f));
        const ImVec2 low = ImGui::GetItemRectMin();
        const ImVec2 high = ImGui::GetItemRectMax();
        const ImVec2 pad = ImGui::GetStyle().FramePadding;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddText(ImVec2(low.x + pad.x, low.y + pad.y), ImGui::GetColorU32(ImGuiCol_Text), label);
        draw->AddText(ImVec2(high.x - ImGui::CalcTextSize(value.c_str()).x - pad.x, low.y + pad.y),
                      ImGui::GetColorU32(mcla::ui::kColorCyan), value.c_str());
        return pressed;
    }

    void DrawPage() {
        if (view_.server != fr::Server::kOk) {
            ImGui::TextColored(mcla::ui::kColorWarn, "%s",
                               view_.server == fr::Server::kNotVerified
                                   ? "This server has not verified your name: no friends on it."
                                   : "Not connected to a server with friends.");
            ImGui::Separator();
        }
        if (page_ == Page::kCard)
            DrawCard();
        else if (page_ == Page::kPlayer)
            DrawPlayer();
        else if (page_ == Page::kBlocked)
            DrawBlocked();
        else
            DrawTabs();
        if (!said_.empty()) {
            ImGui::Spacing();
            Dim(said_);
        }
    }

    void TabButton(Tab tab, const std::string& label) {
        const bool on = tab_ == tab;
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button((label + "###tab" + std::to_string(int(tab))).c_str())) tab_ = tab, said_.clear();
        if (on) ImGui::PopStyleColor();
    }

    void DrawTabs() {
        TabButton(Tab::kFriends, "Friends");
        ImGui::SameLine();
        TabButton(Tab::kRequests,
                  view_.incoming.empty() ? "Requests" : "Requests (" + std::to_string(view_.incoming.size()) + ")");
        ImGui::SameLine();
        TabButton(Tab::kRecent, "Recent");
        ImGui::SameLine();
        TabButton(Tab::kAdd, "Add");
        ImGui::SameLine();
        TabButton(Tab::kPrivacy, "Privacy");
        ImGui::Separator();
        switch (tab_) {
            case Tab::kFriends: DrawFriends(); break;
            case Tab::kRequests: DrawRequests(); break;
            case Tab::kRecent: DrawRecent(); break;
            case Tab::kAdd: DrawAdd(); break;
            case Tab::kPrivacy: DrawPrivacy(); break;
        }
    }

    static std::string Doing(const fr::Person& p) {
        std::string out;
        if (p.activity != fr::Activity::kUnknown) out += std::string(" - ") + fr::List::ActivityText(p.activity);
        if (!p.car.empty()) out += " - " + p.car;
        return out;
    }

    static std::string Where(const fr::Person& p) {
        if (p.flags & fr::kOnline) {
            if (p.flags & fr::kInvited) return "Invites you";
            if (p.flags & fr::kInMyRoom) return "In your session";
            if (p.flags & fr::kRoomOpen) return "Online - can join" + Doing(p);
            return "Online" + Doing(p);
        }
        return p.last_seen ? "Offline - last seen " + Ago(p.last_seen) : "Offline";
    }

    void OpenPlayer(const fr::Person& p) {
        picked_ = p.id;
        card_xuid_ = p.xuid;
        from_game_ = false;
        said_.clear();
        Go(Page::kPlayer);
    }

    // Joining drives the game's menus, which get no input under this window.
    void Join(const fr::Id& id) {
        fr::Do("join", id);
        Close_();
    }

    void DrawFriends() {
        if (view_.friends.empty()) Dim("No friends yet. Add one with their friend code.");
        for (const fr::Person& p : view_.friends) {
            const std::string where = Where(p);
            if (p.flags & fr::kInvited) {
                const int b = Row(p, where, {{"Accept", true}, {"Dismiss", false}, {"...", false}});
                if (b == 0) Join(p.id);
                if (b == 1) fr::Do("dismiss", p.id);
                if (b == 2) OpenPlayer(p);
            } else if (p.flags & fr::kRoomOpen) {
                const int b = Row(p, where, {{"Join", true}, {"Invite", false}, {"...", false}});
                if (b == 0) Join(p.id);
                if (b == 1) fr::Do("invite", p.id);
                if (b == 2) OpenPlayer(p);
            } else if (p.flags & fr::kOnline) {
                const int b = Row(p, where, {{"Invite", false}, {"...", false}});
                if (b == 0) fr::Do("invite", p.id);
                if (b == 1) OpenPlayer(p);
            } else if (Row(p, where, {{"...", false}}) == 0) {
                OpenPlayer(p);
            }
        }
    }

    // Remove and Block ask once: the button has to be pressed again.
    bool Confirmed(int which, const char* label) {
        const std::string text = confirm_ == which ? std::string("Press again: ") + label : std::string(label);
        if (!ImGui::Button((text + "###confirm" + std::to_string(which)).c_str(), ImVec2(-1.0f, 0.0f))) return false;
        if (confirm_ == which) return true;
        confirm_ = which;
        return false;
    }

    void DrawPlayer() {
        const auto it = std::find_if(view_.friends.begin(), view_.friends.end(),
                                     [&](const fr::Person& p) { return p.id == picked_; });
        if (it == view_.friends.end()) {
            Go(Page::kTabs);
            return;
        }
        ImGui::PushFont(nullptr, kTextSize * 1.3f);
        ImGui::TextUnformatted(it->nick.c_str());
        ImGui::PopFont();
        if (const std::string date = Date(it->since); !date.empty()) Dim("Friends since " + date);
        ImGui::Separator();
        if (Option("Favorite", it->favorite ? "On" : "Off")) fr::Do("favorite", picked_);
        if (Option("View profile", ">")) {
            OpenCard(it->xuid);
            from_game_ = false;
        }
        if (Confirmed(1, "Remove friend")) {
            fr::Do("remove", picked_);
            Go(Page::kTabs);
        }
        ImGui::PushStyleColor(ImGuiCol_Text, mcla::ui::kColorBad);
        const bool block = Confirmed(2, "Block");
        ImGui::PopStyleColor();
        if (block) {
            fr::Do("block", picked_);
            Go(Page::kTabs);
        }
        Dim("A blocked player is not told, and can no longer see you, invite you or ask again.");
    }

    void DrawRequests() {
        Section("RECEIVED");
        if (view_.incoming.empty()) Dim("Nothing waiting.");
        for (const fr::Person& p : view_.incoming) {
            const int b = Row(p, "Wants to be your friend", {{"Accept", true}, {"Decline", false}, {"Block", false}});
            if (b == 0) fr::Do("accept", p.id);
            if (b == 1) fr::Do("decline", p.id);
            if (b == 2) fr::Do("block", p.id);
        }
        Section("SENT");
        if (view_.sent.empty() && view_.waiting.empty()) Dim("Nothing waiting.");
        for (const fr::Person& p : view_.sent)
            if (Row(p, "Waiting for an answer", {{"Cancel", false}}) == 0) fr::Do("remove", p.id);
        for (const std::string& code : view_.waiting)
            Dim("Code " + code + ": the request goes when its owner is online.");
    }

    void DrawRecent() {
        Dim("Players you shared a session with in the last 30 days.");
        if (view_.recent.empty()) Dim("Nobody yet.");
        for (const fr::Person& p : view_.recent) {
            if (p.guest) {
                Row(p, "Guest - " + Ago(p.when), {});
                continue;
            }
            const int b = Row(p, Ago(p.when), {{"Add friend", false}, {"Block", false}});
            if (b == 0) fr::Do("add", p.id);
            if (b == 1) fr::Do("block", p.id);
        }
    }

    void DrawAdd() {
        Section("YOUR FRIEND CODE");
        if (!view_.code_enabled) {
            Dim("Turned off under Privacy.");
        } else if (view_.code.empty()) {
            Dim("Not connected.");
        } else {
            ImGui::PushFont(nullptr, kTextSize * 1.4f);
            ImGui::TextUnformatted(view_.code.c_str());
            ImGui::PopFont();
            if (ImGui::Button("Copy")) SetClipboard(view_.code), said_ = "Code copied.";
            ImGui::SameLine();
            if (ImGui::Button("New code")) fr::Do("newcode");
        }
        ImGui::Separator();
        Section("ADD SOMEONE");
        const float buttons = ButtonWidth("Paste") + ButtonWidth("Send request") + ImGui::GetStyle().ItemSpacing.x * 2.0f;
        ImGui::SetNextItemWidth(-buttons);
        const bool enter = ImGui::InputTextWithHint("##friendcode", "their code", code_, sizeof(code_),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Paste")) std::snprintf(code_, sizeof(code_), "%s", ClipboardText().c_str());
        ImGui::SameLine();
        if ((Primary("Send request") || enter) && code_[0]) {
            fr::Do(std::string("add ") + code_);
            std::memset(code_, 0, sizeof(code_));
        }
    }

    void DrawPrivacy() {
        using V = fr::Visibility;
        using P = fr::JoinPolicy;
        const V v = view_.visibility;
        if (Option("Appear", v == V::kOnline ? "Online" : v == V::kOffline ? "Offline" : "Only in a session"))
            fr::Do(std::string("visibility ") + (v == V::kOnline ? "session" : v == V::kSessionOnly ? "offline" : "online"));
        const P p = view_.policy;
        if (Option("Who can join me", p == P::kFriends ? "Friends" : p == P::kInviteOnly ? "Invited only" : "Nobody"))
            fr::Do(std::string("join_policy ") + (p == P::kFriends ? "invite" : p == P::kInviteOnly ? "nobody" : "friends"));
        if (Option("Friend requests", view_.inbox_open ? "On" : "Off"))
            fr::Do(std::string("requests ") + (view_.inbox_open ? "off" : "on"));
        if (Option("Add me by code", view_.code_enabled ? "On" : "Off"))
            fr::Do(std::string("codes ") + (view_.code_enabled ? "off" : "on"));
        if (Option("Show when I was last seen", view_.show_last_seen ? "On" : "Off"))
            fr::Do(std::string("lastseen ") + (view_.show_last_seen ? "off" : "on"));
        if (Option("Show what I'm doing", view_.show_presence ? "On" : "Off"))
            fr::Do(std::string("presence ") + (view_.show_presence ? "off" : "on"));
        if (Option("Blocked players", std::to_string(view_.blocked.size()))) Go(Page::kBlocked);
        if (Option("Friends' pictures", view_.show_pictures ? "Shown" : "Hidden"))
            fr::SetShowPictures(!view_.show_pictures);
        if (Option("My profile", ">")) hub::Get().wanted = hub::kProfile;
    }

    void DrawBlocked() {
        Section("BLOCKED PLAYERS");
        if (view_.blocked.empty()) Dim("Nobody.");
        for (const fr::Person& p : view_.blocked)
            if (Row(p, "Blocked", {{"Unblock", false}}) == 0) fr::Do("unblock", p.id);
    }

    void Close_() {
        g_open.store(false);
        from_game_ = false;
        pad_block_.Set(false);
        auto& io = ui_->GetImGuiIO();
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ReleaseBrowserGamepad();
    }

    rex::ui::IUISystem* ui_;
    mcla::ui::InputBlock pad_block_;
    fr::View view_;
    std::shared_ptr<fr::Picture> preview_;
    uint32_t seen_picture_ = 0;
    Tab tab_ = Tab::kFriends;
    Page page_ = Page::kTabs;
    fr::Id picked_{};
    int confirm_ = 0;  // the button waiting for its second press
    bool first_frame_ = false;
    uint32_t seen_reply_ = 0;
    std::string said_;
    char code_[40] = {};
    char about_[fr::kAboutSize] = {};
    std::string about_seen_;
    fr::PictureCache<mcla::ui::IconTexture> textures_;
    std::vector<std::unique_ptr<mcla::ui::IconTexture>> retiring_;
    uint64_t card_xuid_ = 0;
    bool from_game_ = false;  // the card was opened by the game: BACK leaves
};

}  // namespace

namespace {

// What happened while the window is shut, one line at a time, top right.
class FriendNoticeDialog final : public mcla::ui::PanelDialog {
protected:
    void OnDraw(ImGuiIO& io) override {
        const auto now = std::chrono::steady_clock::now();
        if (now >= until_) {
            if (!fr::TakeNotice(text_)) return;
            until_ = now + std::chrono::seconds(6);
        }
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 16.0f, 16.0f), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(320.0f, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                                       ImGuiWindowFlags_AlwaysAutoResize;
        if (mcla::ui::BeginPanel("##larecomp_friend_notice", "FRIENDS", mcla::ui::PanelIcon::kInfo, flags, {}, 22.0f)) {
            ImGui::TextUnformatted(text_.c_str());
            ImGui::TextDisabled("Open Friends in LARecomp Online or SYSTEM LINK");
        }
        mcla::ui::EndPanel();
    }

private:
    std::string text_;
    std::chrono::steady_clock::time_point until_{};
};

}  // namespace

void FriendsWindowOpen() { g_open_asked.store(true); }

void FriendsDrawOwnCard() {
    if (g_dialog) g_dialog->DrawProfileCard();
}

void FriendsCardOpen(uint64_t xuid) { g_card_asked.store(xuid); }

void StartFriendsWindow(rex::ui::IUISystem& ui) {
    if (g_dialog) return;
    ui.AddDialog(std::make_unique<FriendsDialog>(ui));
    ui.AddDialog(std::make_unique<FriendNoticeDialog>());
}

void FriendsKeyPressed() {
    hub::Toggle();
}

bool FriendsCapturesInput() { return g_open.load(std::memory_order_relaxed); }

}  // namespace larecomp

// SPDX-License-Identifier: GPL-3.0-only
// The game's side of the lobby chat. The box's layout and history follow the
// standalone "lobby text chat" module of the LARecomp F6 source port.

#include "mc_engine/wheel/wheel_setup_view.h"
#include "chat.h"
#include "room_queue.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>

#include <rex/path_settings.h>
#include <rex/ui/ui_system.h>
#include <rex/xam/title_channel.h>

#include "chat_layout.h"
#include "larecomp_log.h"
#include "profile/larecomp_profile_store.h"
#include "settings/larecomp_settings.h"
#include "mc_engine/online/protocol/chat_protocol.h"
#include "mc_engine/online/car_guard_rules.h"
#include "mc_engine/online/crews/crew_client.h"
#include "mc_engine/online/friends/friends.h"
#include "mc_engine/online/local_date.h"
#include "mc_engine/online/system_link.h"
#include "mc_engine/online/identity/identity_store.h"
#include "mc_engine/online/identity/identity_ui.h"
#include "mc_engine/online/friends/friends_ui.h"
#include "mc_engine/modloader/modsbrowser/mod_browser_ui.h"
#include "mc_engine/hooks/vehicle_rename_ui.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"
#include "mc_engine/ui/settings.h"
#include "mc_engine/online/server_browser/browser_ui.h"

namespace larecomp {
namespace {

constexpr size_t kHistory = 128;
constexpr int64_t kLineLifeMs = 10 * 60 * 1000;
// The session flag can drop for a moment between screens; the history goes only
// after it stayed down this long.
constexpr int64_t kSessionGoneMs = 10000;
// The key that opened the box also types its character; drop what arrives then.
constexpr int64_t kOpenKeyMs = 120;
// A note waits this long for the session it is about.
constexpr int64_t kNoteWaitMs = 30 * 1000;
constexpr int64_t kFadeMs = 600;
constexpr int64_t kNickReadMs = 1000;
// Bytes left in the draft from which the box counts them down.
constexpr size_t kCountFrom = 60;

// The players' names. The yellow is left to the chat's own notes, the teal to this player.
constexpr ImVec4 kNameColors[] = {
    {0.98f, 0.62f, 0.32f, 1.0f}, {0.56f, 0.86f, 0.42f, 1.0f}, {0.52f, 0.72f, 1.00f, 1.0f}, {0.98f, 0.56f, 0.74f, 1.0f},
    {0.78f, 0.62f, 1.00f, 1.0f}, {0.98f, 0.50f, 0.46f, 1.0f}, {0.72f, 0.84f, 0.92f, 1.0f}, {0.86f, 0.74f, 0.54f, 1.0f},
};

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

struct Line {
    int64_t at = 0;
    std::string name;  // empty = a note from the chat itself
    std::string text;
    std::string stamp{};  // local time, "21:07"
    bool mention = false;
    uint32_t serial = 0;  // stays the line's own while older ones leave the history
};

// A line on its way to the relay.
struct Say {
    std::string text;
    bool typed = true;  // by the player, who is told when it does not arrive
};

// Writes to the config file this run loaded, which is what the next start reads.
void Write(const std::vector<profiles::ConfigEdit>& edits) {
    if (!profiles::EditConfig(rex::GetPathSettings().config_file.Get(), edits)) {
        LARECOMP_APP_WARN("[chat] could not save the chat box's settings");
    }
}

// Sets a setting now and in the config file.
void Keep(const char* name, const std::string& value) {
    cvar::SetFlagByName(name, value);
    Write({{name, value}});
}

chat::Layout SavedLayout() {
    namespace ls = larecomp::settings;
    return {ls::online_chat_x.Get(), ls::online_chat_y.Get(), ls::online_chat_width.Get(), ls::online_chat_height.Get()};
}

void KeepLayout(const chat::Layout& layout) {
    const std::pair<const char*, double> values[] = {{"online_chat_x", layout.x},
                                                     {"online_chat_y", layout.y},
                                                     {"online_chat_width", layout.w},
                                                     {"online_chat_height", layout.h}};
    std::vector<profiles::ConfigEdit> edits;
    for (const auto& [name, value] : values) {
        const std::string text = std::format("{:.4f}", value);
        cvar::SetFlagByName(name, text);
        edits.push_back({name, text});
    }
    Write(edits);
}

// What the receive thread and the game leave for the UI thread.
struct Incoming : chat::RoomQueue<Line> {
    std::mutex mutex;
};
Incoming& In() {
    static Incoming* in = new Incoming();  // the receive thread may outlive the statics
    return *in;
}

std::atomic<bool> g_open_asked{false};
std::atomic<bool> g_captures{false};

// Called on the SDK's receive thread. Everything here comes off the network.
void OnTitleMessage(void*, uint8_t type, const uint8_t* body, size_t len) {
    // The SDK has one handler; friends' messages share the channel.
    if (type > chat::kChatDeliverAck) {
        friends::OnTitleMessage(type, body, len);
        return;
    }
    const auto room = online::room_generation.Current();
    Incoming& in = In();
    if (type == chat::kChatSendAck) {
        chat::AckBody ack{};
        if (len != sizeof(ack)) return;
        std::memcpy(&ack, body, sizeof(ack));
        std::lock_guard<std::mutex> lock(in.mutex);
        if (!in.Select(room, online::room_generation.Current())) return;
        if (in.acked.size() < chat::kQueueMax) in.acked.push_back(ack.id);
        return;
    }
    if (type != chat::kChatDeliver) return;
    chat::DeliverBody head{};
    if (len < sizeof(head)) return;
    std::memcpy(&head, body, sizeof(head));
    if (head.len > chat::kTextMax || len != sizeof(head) + head.len) return;

    // Acknowledged here, so a stalled frame does not make the relay give up.
    const chat::AckBody ack{head.id};
    if (SystemLinkOnlineConnected() && SystemLinkSessionUp() && room == online::room_generation.Current())
        rex::xam::SendTitleMessage(chat::kChatDeliverAck, &ack, sizeof(ack));

    const char* end = static_cast<const char*>(std::memchr(head.name, 0, sizeof(head.name)));
    const std::string_view name(head.name, end ? static_cast<size_t>(end - head.name) : sizeof(head.name));
    const std::string_view text(reinterpret_cast<const char*>(body + sizeof(head)), head.len);
    if (!chat::ValidName(name) || !chat::ValidText(text)) return;

    std::lock_guard<std::mutex> lock(in.mutex);
    if (!in.Select(room, online::room_generation.Current())) return;
    if (in.has_last && in.last_id == head.id) return;  // a resend: our ack was lost
    in.has_last = true;
    in.last_id = head.id;
    if (in.lines.size() < kHistory) in.lines.push_back({NowMs(), std::string(name), std::string(text)});
}

bool OtherOverlayOpen() {
    return mcla::ui::SettingsOpen() || ModBrowserCapturesInput() || IdentityCapturesInput() || FriendsCapturesInput() ||
           VehicleRenameCapturesInput() || ServerBrowserWindowOpen() || larecomp::wheel::SetupIsOpen();
}

class ChatDialog final : public mcla::ui::PanelDialog {
 public:
    ChatDialog() {
        outbox_.Seed(static_cast<uint32_t>(NowMs()));
        rex::xam::SetTitleMessageHandler(&OnTitleMessage, nullptr);
    }
    ~ChatDialog() override {
        rex::xam::SetTitleMessageHandler(nullptr, nullptr);
        g_captures.store(false);
    }

 protected:
    void OnDraw(ImGuiIO& io) override {
        const int64_t now = NowMs();
        const bool enabled = larecomp::settings::online_chat.Get();
        crews_ = crew::Current();
        const auto room = online::room_generation.Current();
        const bool in_session = SystemLinkOnlineConnected() && SystemLinkSessionUp();
        const bool changed = car_notes_.Session(in_session, now, room);
        if (in_session) session_seen_ms_ = now;
        const bool session_gone = now - session_seen_ms_ > kSessionGoneMs;
        if (changed || session_gone) {
            outbox_.Clear();
            own_notices_ = {};
        }
        if (!enabled) outbox_.DropIf([](const Say& say) { return say.typed; });
        if (changed || !enabled || session_gone) Forget();
        Receive(now, enabled, room, in_session, session_gone);
        if (in_session && room == online::room_generation.Current() && SystemLinkOnlineConnected() && SystemLinkSessionUp())
            Send(now);

        if (in_session && now - nick_read_ms_ >= kNickReadMs) {
            nick_read_ms_ = now;
            nick_ = identity::Nick();
        }

        const bool asked = g_open_asked.exchange(false);
        const bool blocked = !enabled || !in_session || OtherOverlayOpen() || io.DisplaySize.x < 1.0f;
        if (blocked) {
            Close(true);
        } else if (asked && !open_) {
            open_ = focus_ = jump_ = true;
            opened_ms_ = now;
            io.InputQueueCharacters.resize(0);
        }
        if (open_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) Escape();
        // Held until the key is up again, or the game would see the same press.
        if (held_key_ != ImGuiKey_None && !ImGui::IsKeyDown(held_key_)) held_key_ = ImGuiKey_None;
        if (!blocked) {
            if (open_) {
                DrawBox(io);
            } else if (now < popup_until_ms_ && !lines_.empty()) {
                DrawPopup(io, now);
            }
        }
        if (!open_) box_drawn_ = false;
        const bool capture = open_ || held_key_ != ImGuiKey_None;
        g_captures.store(capture);
        if (capture) {
            ImGui::SetNextFrameWantCaptureKeyboard(true);
            ImGui::SetNextFrameWantCaptureMouse(true);
        }
    }

 private:
    // One line's text around its name: the rows below go on under the name, set in from where names start.
    struct Flow {
        float stamp_w = 0, name_w = 0;
        float indent = 0;  // of the rows below the first
        const char* first_end = nullptr;  // of the part next to the name
        const char* rest = nullptr;
        float height = 0;
    };

    // Another window took the screen: what was being typed is still there when the box comes back.
    void Close(bool keep_draft) {
        if (!keep_draft) {
            std::memset(draft_, 0, sizeof(draft_));
            sent_.DiscardDraft();
        }
        if (!open_) return;
        open_ = focus_ = scroll_ = jump_ = options_ = false;
        moving_ = focused_ = false;
        unread_ = 0;
        popup_until_ms_ = 0;
    }

    void Escape() {
        held_key_ = ImGuiKey_Escape;
        // The field would take this Escape as "undo my typing": it is let go of first when the press is for a panel.
        if (options_) ImGui::ClearActiveID();
        if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            ImGui::ClosePopupToLevel(0, false);
            focus_ = true;
        } else if (options_) {
            options_ = false;
            focus_ = true;
        } else {
            Close(false);
        }
    }

    void Forget() {
        Close(false);
        lines_.clear();
        popup_until_ms_ = 0;
    }

    void Add(Line line, int64_t now) {
        if (lines_.size() >= kHistory) lines_.pop_front();
        line.stamp = online::LocalDate(static_cast<int64_t>(std::time(nullptr)), "%H:%M");
        line.mention = !line.name.empty() && line.name != nick_ && chat::Mentions(line.text, nick_);
        line.serial = ++last_serial_;
        lines_.push_back(std::move(line));
        if (open_ && !at_end_) ++unread_;
        const int seconds = std::clamp<int>(larecomp::settings::online_chat_popup_seconds.Get(), 0, 60);
        if (seconds) popup_until_ms_ = now + seconds * 1000;
        scroll_ = true;
    }

    // A note that is still in the box is not said again: a car's notice is repeated for the players who come later.
    void AddNote(Line note, int64_t now) {
        for (const Line& line : lines_) {
            if (line.name.empty() && line.text == note.text) return;
        }
        Add(std::move(note), now);
    }

    void Receive(int64_t now, bool keep, uint32_t room, bool connected, bool expired) {
        std::deque<Line> lines;
        std::deque<Line> notes;
        {
            Incoming& in = In();
            std::lock_guard<std::mutex> lock(in.mutex);
            if (!in.Ready(room, online::room_generation.Current(), connected, expired)) return;
            lines.swap(in.lines);
            for (const uint32_t id : in.acked) outbox_.Ack(id);
            in.acked.clear();
            if (car_guard::RoomReportsEnabled()) {
                in.ForwardReports([this](const std::string& text) { return outbox_.Push({text, false}); });
            } else {
                in.says.clear();
                outbox_.DropIf([](const Say& say) { return !say.typed; });
            }
            if (keep) notes.swap(in.notes);
            while (!in.notes.empty() && now - in.notes.front().at > kNoteWaitMs) in.notes.pop_front();
        }
        if (keep) {
            for (Line& line : notes) AddNote(std::move(line), now);
        }
        for (Line& line : lines) {
            if (own_notices_.Take(line.name, line.text, now)) continue;
            if (!keep || muted_.count(line.name)) continue;
            const auto note = chat::CarNoticeBody(line.text);
            if (note.empty()) {
                Add(std::move(line), now);
            } else if (car_notes_.Take(line.name, line.text, larecomp::settings::online_car_guard_notice.Get())) {
                line.text.erase(0, chat::kCarNotice.size());
                Add(std::move(line), now);
            }
        }
        while (!lines_.empty() && now - lines_.front().at > kLineLifeMs) lines_.pop_front();
    }

    void Send(int64_t now) {
        const bool gave_up = outbox_.Tick(now, [this, now](uint32_t id, const Say& say) {
            const std::string& text = say.text;
            sending_typed_ = say.typed;
            if (!say.typed) own_notices_.Sent(id, identity::Nick(), text, now);
            uint8_t body[sizeof(chat::SendBody) + chat::kTextMax];
            const chat::SendBody head{id, static_cast<uint16_t>(text.size())};
            std::memcpy(body, &head, sizeof(head));
            std::memcpy(body + sizeof(head), text.data(), text.size());
            rex::xam::SendTitleMessage(chat::kChatSend, body, sizeof(head) + text.size());
        });
        if (gave_up && !sending_typed_) own_notices_.Failed();
        if (gave_up && sending_typed_) Add({now, {}, "Message not delivered. This server may not have chat."}, now);
    }

    static int OnInput(ImGuiInputTextCallbackData* data) {
        auto* self = static_cast<ChatDialog*>(data->UserData);
        if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter) {
            return NowMs() - self->opened_ms_ < kOpenKeyMs ? 1 : 0;
        }
        if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways) {
            // The field selects its text when it is given the keyboard, and the next key would replace the draft.
            if (std::exchange(self->focused_, false)) {
                data->ClearSelection();
                data->CursorPos = data->BufTextLen;
            }
            return 0;
        }
        const std::string* line =
            data->EventKey == ImGuiKey_UpArrow
                ? self->sent_.Older(std::string_view(data->Buf, static_cast<size_t>(data->BufTextLen)))
                : self->sent_.Newer();
        if (line) {
            data->DeleteChars(0, data->BufTextLen);
            data->InsertChars(0, line->c_str());
        }
        return 0;
    }

    static float TextScale() {
        return static_cast<float>(std::clamp<int>(larecomp::settings::online_chat_text_size.Get(), 60, 160)) / 100.0f;
    }

    static float Percent(int value) { return static_cast<float>(std::clamp(value, 0, 100)) / 100.0f; }

    // Text with a dark edge, readable over the road with no background at all.
    static void Shadowed(ImVec2 at, const ImVec4& color, const char* begin, const char* end = nullptr,
                         float wrap = 0.0f) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        ImFont* font = ImGui::GetFont();
        const float size = ImGui::GetFontSize();
        const float off = std::max(1.0f, size / 18.0f);
        const ImU32 dark = ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.85f * color.w));
        draw->AddText(font, size, ImVec2(at.x + off, at.y + off), dark, begin, end, wrap);
        draw->AddText(font, size, at, ImGui::GetColorU32(color), begin, end, wrap);
    }

    // A player's crew, in front of the name: the same plate the game's own player lists have.
    static constexpr float kCrewGap = 0.35f;  // to the name, in sizes of the letters

    static float CrewWidth(const crew::Look& look, float size) {
        const float symbol = crew::FindSymbol(look.symbol) ? size * 0.85f : 0.0f;
        return ImGui::GetFont()->CalcTextSizeA(size * 0.8f, FLT_MAX, 0.0f, look.tag.c_str()).x + symbol + size * 0.6f;
    }

    static void DrawCrew(const crew::Look& look, ImVec2 at, float size) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float alpha = ImGui::GetStyle().Alpha;
        const auto color = [alpha](uint32_t rgb) {
            return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, int(255.0f * alpha));
        };
        const ImU32 ink = color(crew::kInk);
        draw->AddRectFilled(at, ImVec2(at.x + CrewWidth(look, size), at.y + size), color(look.rgb), size * 0.14f);
        float x = at.x + size * 0.3f;
        if (const crew::Symbol* symbol = crew::FindSymbol(look.symbol)) {
            const float side = size * 0.72f, top = at.y + (size - side) / 2;
            const auto point = [&](int i) {
                return ImVec2(x + side * symbol->xy[2 * i] / 1000.0f, top + side * symbol->xy[2 * i + 1] / 1000.0f);
            };
            // Neighbouring triangles with soft edges would show the seams.
            const ImDrawListFlags flags = draw->Flags;
            draw->Flags &= ~ImDrawListFlags_AntiAliasedFill;
            for (int i = 0; i + 2 < symbol->vertices; i += 3)
                draw->AddTriangleFilled(point(i), point(i + 1), point(i + 2), ink);
            draw->Flags = flags;
            x += size * 0.85f;
        }
        draw->AddText(ImGui::GetFont(), size * 0.8f, ImVec2(x, at.y + size * 0.1f), ink, look.tag.c_str());
    }

    const crew::Look* CrewOf(const Line& line) const {
        return line.name.empty() || muted_.count(line.name) ? nullptr : crews_->Of(line.name);
    }

    Flow Measure(const Line& line, float width) const {
        Flow flow;
        ImFont* font = ImGui::GetFont();
        const float size = ImGui::GetFontSize();
        const char* begin = line.text.c_str();
        const char* end = begin + line.text.size();
        const float space = size * 0.35f;
        if (larecomp::settings::online_chat_timestamps.Get() && !line.stamp.empty()) {
            flow.stamp_w = ImGui::CalcTextSize(line.stamp.c_str()).x + space;
        }
        if (!line.name.empty()) flow.name_w = ImGui::CalcTextSize(line.name.c_str()).x + space;
        if (const crew::Look* look = CrewOf(line)) flow.name_w += CrewWidth(*look, size) + size * kCrewGap;
        const float room = width - flow.stamp_w - flow.name_w;
        flow.first_end = room > size * 2.0f ? font->CalcWordWrapPosition(size, begin, end, room) : begin;
        if (flow.first_end != end && std::find(begin, flow.first_end, ' ') == flow.first_end && *flow.first_end != ' ') {
            // The first word was cut: it goes whole to the next row when it fits there.
            const char* word_end = std::find(begin, end, ' ');
            if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, begin, word_end).x <= width) flow.first_end = begin;
        }
        flow.rest = std::find_if(flow.first_end, end, [](char c) { return c != ' '; });
        flow.indent = flow.stamp_w + size;
        flow.height = size;
        if (flow.rest != end) flow.height += font->CalcTextSizeA(size, FLT_MAX, width - flow.indent, flow.rest, end).y;
        return flow;
    }

    ImVec4 NameColor(const std::string& name) const {
        if (!larecomp::settings::online_chat_name_colors.Get()) return mcla::ui::kColorYellow;
        if (name == nick_) return mcla::ui::kColorCyan;
        return kNameColors[chat::NameColorIndex(name, std::size(kNameColors))];
    }

    void DrawLine(const Line& line, float width) {
        const Flow flow = Measure(line, width);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float size = ImGui::GetFontSize();
        const char* begin = line.text.c_str();
        const char* end = begin + line.text.size();
        const bool muted = muted_.count(line.name) != 0;
        ImGui::PushID(static_cast<int>(line.serial));
        if (line.mention && !muted) {
            ImVec4 tint = mcla::ui::kColorYellow;
            tint.w = 0.16f;
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x - 4.0f, at.y - 1.0f),
                                                      ImVec2(at.x + width + 4.0f, at.y + flow.height + 2.0f),
                                                      ImGui::GetColorU32(tint), 3.0f);
        }
        if (flow.stamp_w > 0.0f) Shadowed(at, mcla::ui::kColorTextDim, line.stamp.c_str());
        const float name_x = at.x + flow.stamp_w;
        ImVec2 name_at(name_x, at.y);
        if (const crew::Look* look = CrewOf(line)) {
            DrawCrew(*look, ImVec2(name_x, at.y + size * 0.08f), size);
            name_at.x += CrewWidth(*look, size) + size * kCrewGap;
        }
        if (!line.name.empty()) {
            const ImVec4 color = muted ? mcla::ui::kColorTextDim : NameColor(line.name);
            Shadowed(name_at, color, line.name.c_str());
            const ImVec2 name_size = ImGui::CalcTextSize(line.name.c_str());
            if (open_ && name_size.x > 0.0f) {
                ImGui::SetCursorScreenPos(name_at);
                if (ImGui::InvisibleButton("##name", name_size)) ImGui::OpenPopup("##player");
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Mention, mute or copy");
                    ImGui::GetWindowDrawList()->AddLine(ImVec2(name_at.x, name_at.y + size),
                                                        ImVec2(name_at.x + name_size.x, name_at.y + size),
                                                        ImGui::GetColorU32(color));
                }
                DrawPlayerMenu(line, muted);
            }
        }
        const ImVec2 text_at(name_x + flow.name_w, at.y);
        if (muted) {
            Shadowed(text_at, mcla::ui::kColorTextDim, "(muted)");
        } else {
            const ImVec4& color = line.name.empty() ? mcla::ui::kColorWarn : mcla::ui::kColorTextWhite;
            if (flow.first_end != begin) Shadowed(text_at, color, begin, flow.first_end);
            if (flow.rest != end) {
                Shadowed(ImVec2(at.x + flow.indent, at.y + size), color, flow.rest, end, width - flow.indent);
            }
        }
        ImGui::SetCursorScreenPos(at);
        ImGui::Dummy(ImVec2(width, muted ? size : flow.height));
        ImGui::PopID();
    }

    void DrawPlayerMenu(const Line& line, bool muted) {
        if (!ImGui::BeginPopup("##player")) return;
        ImGui::TextColored(NameColor(line.name), "%s", line.name.c_str());
        ImGui::Separator();
        if (line.name != nick_ && ImGui::Selectable("Mention")) {
            const std::string text = line.name + " ";
            const size_t used = std::strlen(draft_);
            const bool space = used && draft_[used - 1] != ' ';
            if (used + space + text.size() <= chat::kTextMax) {
                std::memcpy(draft_ + used, " ", space);
                std::memcpy(draft_ + used + space, text.c_str(), text.size() + 1);
            }
            focus_ = true;
        }
        // Also under your own name: another player may carry it.
        if (ImGui::Selectable(muted ? "Unmute" : "Mute")) {
            if (muted) {
                muted_.erase(line.name);
            } else {
                muted_.insert(line.name);
            }
            focus_ = true;
        }
        if (!muted && ImGui::Selectable("Copy message")) {
            ImGui::SetClipboardText(line.text.c_str());
            focus_ = true;
        }
        ImGui::EndPopup();
    }

    // The new lines while the box is closed. Takes no input.
    void DrawPopup(ImGuiIO& io, int64_t now) {
        const float base = ImGui::GetFontSize();
        const chat::Box box = chat::Whole(chat::Place(SavedLayout(), io.DisplaySize.x, io.DisplaySize.y, base));
        const float fade = std::min(1.0f, static_cast<float>(popup_until_ms_ - now) / static_cast<float>(kFadeMs));
        const float opacity = Percent(larecomp::settings::online_chat_popup_opacity.Get());
        const ImVec2 padding(14.0f, 10.0f);
        const float width = box.w - 2 * padding.x;
        const float gap = 4.0f;

        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * TextScale());
        const float hint = ImGui::GetFontSize();
        float height = 2 * padding.y + hint;
        size_t first = lines_.size();
        const size_t most = static_cast<size_t>(std::clamp<int>(larecomp::settings::online_chat_popup_lines.Get(), 1, 10));
        while (first > 0 && lines_.size() - first < most) {
            const float line = Measure(lines_[first - 1], width).height + gap;
            if (first < lines_.size() && height + line > box.h) break;
            height += line;
            --first;
        }

        const chat::Box at = chat::PopupBox(box, height, io.DisplaySize.y);
        ImGui::SetNextWindowPos(ImVec2(at.x, at.y));
        ImGui::SetNextWindowSize(ImVec2(at.w, at.h));
        ImGui::SetNextWindowBgAlpha(opacity * fade);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * fade);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, gap));
        if (ImGui::Begin("##larecomp_chat_new", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
                             ImGuiWindowFlags_NoFocusOnAppearing)) {
            for (size_t i = first; i < lines_.size(); ++i) DrawLine(lines_[i], width);
            const std::string reply = mcla::ui::BindText("chat", "chat key") + " to reply";
            Shadowed(ImGui::GetCursorScreenPos(), mcla::ui::kColorTextDim, reply.c_str());
        }
        ImGui::End();
        ImGui::PopStyleVar(4);
        ImGui::PopFont();
    }

    void DrawBox(ImGuiIO& io) {
        const float base = ImGui::GetFontSize();
        const ImVec2 screen = io.DisplaySize;
        // ImGui moves and sizes the window while the button is down; the settings take the result when it is let go.
        const bool held = box_drawn_ && ImGui::IsMouseDown(ImGuiMouseButton_Left);
        chat::Box box = chat::Whole(chat::Place(SavedLayout(), screen.x, screen.y, base));
        if (dragged_ && !held) {
            dragged_ = false;
            KeepLayout(chat::Dragged(SavedLayout(), box, live_, screen.x, screen.y));
            box = chat::Whole(chat::Place(SavedLayout(), screen.x, screen.y, base));
            focus_ = !options_;
        }
        if (!held) {
            ImGui::SetNextWindowPos(ImVec2(box.x, box.y));
            ImGui::SetNextWindowSize(ImVec2(box.w, box.h));
        }
        const chat::SizeLimits limits = chat::Limits(screen.x, screen.y, base);
        ImGui::SetNextWindowSizeConstraints(ImVec2(limits.min_w, limits.min_h), ImVec2(limits.max_w, limits.max_h));
        const float opacity = Percent(preview_popup_ ? larecomp::settings::online_chat_popup_opacity.Get()
                                                     : larecomp::settings::online_chat_opacity.Get());
        ImGui::SetNextWindowBgAlpha(opacity);
        // A clear box keeps a faint edge, to be grabbed by.
        ImVec4 border = ImGui::GetStyleColorVec4(ImGuiCol_Border);
        border.w *= 0.3f + 0.7f * opacity;
        ImGui::PushStyleColor(ImGuiCol_Border, border);
        if (ImGui::Begin("##larecomp_chat", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav)) {
            const ImVec2 pos = ImGui::GetWindowPos();
            const ImVec2 size = ImGui::GetWindowSize();
            if (held) {
                live_ = {pos.x, pos.y, size.x, size.y};
                dragged_ = std::abs(pos.x - box.x) >= 1.0f || std::abs(pos.y - box.y) >= 1.0f ||
                           std::abs(size.x - box.w) >= 1.0f || std::abs(size.y - box.h) >= 1.0f;
            }
            DrawHeader();
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * TextScale());
            DrawLines();
            DrawInput();
            MoveBox();
            ImGui::PopFont();
            box = {pos.x, pos.y, size.x, size.y};
        }
        ImGui::End();
        ImGui::PopStyleColor();
        box_drawn_ = open_;
        KeepKeyboard();
        if (options_) {
            DrawOptions(box, screen);
        } else {
            preview_popup_ = false;
        }
    }

    // The box is moved by its title row or by the frame around its contents, nowhere else: a drag over the messages
    // or a name leaves it where it is. The edges size it, which ImGui does.
    void MoveBox() {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const ImVec2 pos = ImGui::GetWindowPos();
        if (moving_) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                ImGui::SetWindowPos(ImVec2(mouse.x - grab_.x, mouse.y - grab_.y));
                return;
            }
            moving_ = false;
        }
        const ImVec2 size = ImGui::GetWindowSize();
        const ImVec2 pad = ImGui::GetStyle().WindowPadding;
        // The window itself: not the list of messages, an item or an edge being sized.
        if (!ImGui::IsWindowHovered() || ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive()) return;
        const bool title = mouse.y < pos.y + header_height_;
        const bool frame = mouse.x < pos.x + pad.x || mouse.x > pos.x + size.x - pad.x ||
                           mouse.y > pos.y + size.y - pad.y;
        if (!title && !frame) return;
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            moving_ = true;
            grab_ = ImVec2(mouse.x - pos.x, mouse.y - pos.y);
        }
    }

    // A click on anything else in the chat leaves the keyboard with the text field once the button is up. The name
    // menu keeps it while it is open.
    void KeepKeyboard() {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
            focused_ = false;
            return;
        }
        if (open_ && !focus_ && !focused_ && !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            focus_ = true;
        }
    }

    // The title row and the options.
    void DrawHeader() {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const float row = ImGui::GetFrameHeight();
        const float text_y = at.y + (row - ImGui::GetFontSize()) * 0.5f;
        const char* title = "LOBBY CHAT";
        Shadowed(ImVec2(at.x, text_y), mcla::ui::kColorYellow, title);
        const float title_w = ImGui::CalcTextSize(title).x;
        const float button_w = ImGui::CalcTextSize("Options").x + 2 * ImGui::GetStyle().FramePadding.x;

        const size_t left = chat::kTextMax - std::strlen(draft_);
        const std::string hint = left <= kCountFrom ? std::format("{} left", left) : "Enter sends, Esc closes";
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.8f);
        const float hint_x = at.x + title_w + 14.0f;
        if (hint_x + ImGui::CalcTextSize(hint.c_str()).x < at.x + width - button_w - 8.0f) {
            Shadowed(ImVec2(hint_x, at.y + (row - ImGui::GetFontSize()) * 0.5f),
                     left <= kCountFrom ? mcla::ui::kColorWarn : mcla::ui::kColorTextDim, hint.c_str());
        }
        ImGui::PopFont();

        ImGui::SetCursorScreenPos(ImVec2(at.x + width - button_w, at.y));
        if (ImGui::Button("Options")) {
            options_ = !options_;
            focus_ = !options_;
        }
        ImGui::Separator();
        header_height_ = ImGui::GetCursorScreenPos().y - ImGui::GetWindowPos().y;
    }

    void DrawLines() {
        const float footer = -ImGui::GetFrameHeightWithSpacing();
        if (ImGui::BeginChild("##lines", ImVec2(0.0f, footer), ImGuiChildFlags_None)) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 4.0f));
            // Another box or text size moves the end: a list that was at its end stays there.
            const float scroll_max = ImGui::GetScrollMaxY();
            if (at_end_ && scroll_max != scroll_max_) jump_ = true;
            scroll_max_ = scroll_max;
            at_end_ = ImGui::GetScrollY() >= scroll_max - 3.0f;
            const float width = ImGui::GetContentRegionAvail().x - 4.0f;
            if (lines_.empty()) {
                Shadowed(ImGui::GetCursorScreenPos(), mcla::ui::kColorTextDim,
                         "Send a message to everyone in this lobby.", nullptr, width);
            }
            for (const Line& line : lines_) DrawLine(line, width);
            if (jump_ || (scroll_ && at_end_)) {
                ImGui::SetScrollHereY(1.0f);
                at_end_ = true;
            }
            jump_ = scroll_ = false;
            if (at_end_) unread_ = 0;
            if (unread_ > 0) {
                const std::string text = std::format("{} new below", unread_);
                const ImVec2 pos = ImGui::GetWindowPos();
                const ImVec2 size = ImGui::GetWindowSize();
                const ImVec2 pad = ImGui::GetStyle().FramePadding;
                ImGui::SetCursorScreenPos(
                    ImVec2(pos.x + size.x - ImGui::CalcTextSize(text.c_str()).x - 2 * pad.x - 14.0f,
                           pos.y + size.y - ImGui::GetFrameHeight()));
                if (ImGui::Button((text + "###new").c_str())) jump_ = true;
            }
            ImGui::PopStyleVar();
        }
        ImGui::EndChild();
    }

    void DrawInput() {
        if (focus_) {
            ImGui::SetKeyboardFocusHere();
            focus_ = false;
            focused_ = true;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (!ImGui::InputTextWithHint("##say", "Message everyone", draft_, sizeof(draft_),
                                      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCharFilter |
                                          ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_CallbackAlways,
                                      &OnInput, this)) {
            return;
        }
        focus_ = true;
        const bool blank = std::string_view(draft_).find_first_not_of(' ') == std::string_view::npos;
        // A full queue keeps the draft for another try.
        const bool sent = !blank && chat::ValidText(draft_) && outbox_.Push({draft_});
        if (sent) {
            sent_.Add(draft_);
            std::memset(draft_, 0, sizeof(draft_));
            jump_ = true;
        }
        // Enter with nothing to say leaves the chat.
        if (blank || (sent && larecomp::settings::online_chat_close_on_send.Get())) {
            Close(false);
            held_key_ = ImGui::IsKeyDown(ImGuiKey_KeypadEnter) ? ImGuiKey_KeypadEnter : ImGuiKey_Enter;
        }
    }

    // A slider that shows its effect at once and is written to the file when it is let go. True while it is held.
    static bool Slider(const char* label, const char* name, int value, int low, int high, const char* format) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
        if (ImGui::SliderInt(label, &value, low, high, format, ImGuiSliderFlags_AlwaysClamp)) {
            cvar::SetFlagByName(name, std::to_string(value));
        }
        const bool active = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit()) Keep(name, std::to_string(value));
        return active;
    }

    static void Toggle(const char* label, const char* name, bool value) {
        if (ImGui::Checkbox(label, &value)) Keep(name, value ? "true" : "false");
    }

    void DrawOptions(const chat::Box& box, ImVec2 screen) {
        // Next to the box, on the side with room.
        const float gap = 8.0f;
        float x = box.x + box.w + gap;
        if (x + options_size_.x > screen.x - gap) x = box.x - gap - options_size_.x;
        if (x < gap) x = std::max(gap, screen.x - gap - options_size_.x);
        const float y = std::clamp(box.y, gap, std::max(gap, screen.y - gap - options_size_.y));
        ImGui::SetNextWindowPos(ImVec2(x, y));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(screen.x - 2 * gap, screen.y - 2 * gap));
        ImGui::SetNextWindowBgAlpha(0.95f);
        if (ImGui::Begin("##larecomp_chat_options", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize)) {
            namespace ls = larecomp::settings;
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            ImGui::TextColored(mcla::ui::kColorYellow, "CHAT OPTIONS");
            ImGui::Separator();
            Slider("Background", "online_chat_opacity", ls::online_chat_opacity.Get(), 0, 100, "%d%%");
            preview_popup_ = Slider("Background when closed", "online_chat_popup_opacity",
                                    ls::online_chat_popup_opacity.Get(), 0, 100, "%d%%");
            Slider("Text size", "online_chat_text_size", ls::online_chat_text_size.Get(), 60, 160, "%d%%");
            Slider("New lines stay for", "online_chat_popup_seconds", ls::online_chat_popup_seconds.Get(), 0, 60,
                   ls::online_chat_popup_seconds.Get() ? "%d s" : "Never shown");
            Slider("New lines shown", "online_chat_popup_lines", ls::online_chat_popup_lines.Get(), 1, 10, "%d");
            Toggle("Time of each message", "online_chat_timestamps", ls::online_chat_timestamps.Get());
            Toggle("Name colors", "online_chat_name_colors", ls::online_chat_name_colors.Get());
            Toggle("Close after sending", "online_chat_close_on_send", ls::online_chat_close_on_send.Get());
            if (!muted_.empty()) {
                ImGui::Separator();
                ImGui::TextDisabled("Muted players");
                std::string unmute;
                for (const std::string& name : muted_) {
                    ImGui::PushID(name.c_str());
                    if (ImGui::SmallButton("Unmute")) unmute = name;
                    ImGui::SameLine();
                    ImGui::TextUnformatted(name.c_str());
                    ImGui::PopID();
                }
                muted_.erase(unmute);
            }
            ImGui::Separator();
            if (ImGui::Button("Reset position and size")) KeepLayout({});
            ImGui::SameLine();
            if (ImGui::Button("Clear chat")) {
                lines_.clear();
                unread_ = 0;
            }
            ImGui::TextDisabled("Drag the title or the frame to move the box, an edge to resize it.");
            options_size_ = ImGui::GetWindowSize();
        }
        ImGui::End();
    }

    chat::Outbox<Say> outbox_;
    bool sending_typed_ = true;  // the line in flight
    std::deque<Line> lines_;
    std::set<std::string> muted_;
    std::shared_ptr<const crew::List> crews_ = crew::Current();
    car_guard::RoomLines car_notes_;
    chat::NoticeEchoes own_notices_;
    char draft_[chat::kTextMax + 1] = {};
    bool open_ = false;
    bool focus_ = false;    // give the text field the keyboard
    bool focused_ = false;  // it was just given
    bool scroll_ = false;  // a new line came
    bool jump_ = false;    // to the last line, wherever the list is
    bool at_end_ = true;
    float scroll_max_ = 0.0f;
    bool options_ = false;
    bool preview_popup_ = false;  // the closed chat's opacity is being changed
    bool box_drawn_ = false;
    bool dragged_ = false;
    chat::Box live_;  // where the drag has the box
    ImVec2 options_size_{};
    int unread_ = 0;
    uint32_t last_serial_ = 0;
    ImGuiKey held_key_ = ImGuiKey_None;
    bool moving_ = false;
    ImVec2 grab_{};
    float header_height_ = 0.0f;
    chat::SentHistory sent_;
    std::string nick_;
    int64_t nick_read_ms_ = -kNickReadMs;
    int64_t opened_ms_ = 0;
    int64_t popup_until_ms_ = 0;
    int64_t session_seen_ms_ = -kSessionGoneMs;
};

}  // namespace

void StartChat(rex::ui::IUISystem& ui) { ui.AddDialog(std::make_unique<ChatDialog>()); }

void ChatKeyPressed() { g_open_asked.store(true); }

bool ChatCapturesInput() { return g_captures.load(std::memory_order_relaxed); }

void ChatNote(std::string text) {
    const auto room = online::room_generation.Current();
    Incoming& in = In();
    std::lock_guard<std::mutex> lock(in.mutex);
    if (!in.Select(room, online::room_generation.Current())) return;
    if (in.notes.size() < chat::kQueueMax) in.notes.push_back({NowMs(), {}, std::move(text)});
}

bool ChatCarNotice(const std::string& text, uint32_t room) {
    const std::string line = std::string(chat::kCarNotice) + text.substr(0, chat::kTextMax - chat::kCarNotice.size());
    if (!chat::ValidText(line)) return false;
    Incoming& in = In();
    std::lock_guard<std::mutex> lock(in.mutex);
    if (!in.Select(room, online::room_generation.Current()) || in.says.size() >= chat::kQueueMax) return false;
    in.says.push_back(line);
    return true;
}

}  // namespace larecomp

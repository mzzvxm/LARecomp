// SPDX-License-Identifier: GPL-3.0-only
// The game's side of the lobby chat. The box's layout and history follow the
// standalone "lobby text chat" module of the LARecomp F6 source port.

#include "mc_engine/wheel/wheel_setup_view.h"
#include "chat.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>

#include <imgui.h>

#include <rex/ui/ui_system.h>
#include <rex/xam/title_channel.h>

#include "settings/larecomp_settings.h"
#include "mc_engine/online/protocol/chat_protocol.h"
#include "mc_engine/online/friends/friends.h"
#include "mc_engine/online/system_link.h"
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

class ChatSettings final : public rex::SettingOwner {
 public:
    ChatSettings() : SettingOwner("larecomp") { larecomp::settings::RegisterExtraOwner(*this); }
    REX_SETTING(bool, online_chat, true, "Text chat with the players of the online session.");
    REX_SETTING(rex::i32, online_chat_popup_seconds, 8,
                "How long a new chat line stays on screen with the box closed. 0 = never shown that way.");
};
ChatSettings& Settings() {
    static ChatSettings* settings = new ChatSettings();  // lives as long as the registry may ask
    return *settings;
}
[[maybe_unused]] const ChatSettings& g_settings_registered = Settings();

constexpr size_t kHistory = 128;
constexpr int64_t kLineLifeMs = 10 * 60 * 1000;
// The session flag can drop for a moment between screens; the history goes only
// after it stayed down this long.
constexpr int64_t kSessionGoneMs = 10000;
// The key that opened the box also types its character; drop what arrives then.
constexpr int64_t kOpenKeyMs = 120;
// A note waits this long for the session it is about.
constexpr int64_t kNoteWaitMs = 30 * 1000;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

struct Line {
    int64_t at = 0;
    std::string name;  // empty = a note from the chat itself
    std::string text;
};

// A line on its way to the relay.
struct Say {
    std::string text;
    bool typed = true;  // by the player, who is told when it does not arrive
};

// What the receive thread and the game leave for the UI thread.
struct Incoming {
    std::mutex mutex;
    std::deque<Line> lines;
    std::deque<Line> notes;        // of this game
    std::deque<std::string> says;  // car notices to send
    std::deque<uint32_t> acked;
    uint32_t last_id = 0;
    bool has_last = false;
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
    Incoming& in = In();
    if (type == chat::kChatSendAck) {
        chat::AckBody ack{};
        if (len != sizeof(ack)) return;
        std::memcpy(&ack, body, sizeof(ack));
        std::lock_guard<std::mutex> lock(in.mutex);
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
    rex::xam::SendTitleMessage(chat::kChatDeliverAck, &ack, sizeof(ack));

    const char* end = static_cast<const char*>(std::memchr(head.name, 0, sizeof(head.name)));
    const std::string_view name(head.name, end ? static_cast<size_t>(end - head.name) : sizeof(head.name));
    const std::string_view text(reinterpret_cast<const char*>(body + sizeof(head)), head.len);
    if (!chat::ValidName(name) || !chat::ValidText(text)) return;

    std::lock_guard<std::mutex> lock(in.mutex);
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
        const bool enabled = Settings().online_chat.Get();
        const bool in_session = SystemLinkOnlineConnected() && SystemLinkSessionUp();
        if (in_session) session_seen_ms_ = now;
        const bool session_gone = now - session_seen_ms_ > kSessionGoneMs;
        if (session_gone) {
            outbox_.Clear();
            own_notices_.clear();
        }
        if (!enabled || session_gone) Forget();
        Receive(now, enabled && in_session);
        Send(now);

        const bool asked = g_open_asked.exchange(false);
        const bool blocked = !enabled || !in_session || OtherOverlayOpen();
        if (blocked) {
            Close();
        } else if (asked && !open_) {
            open_ = focus_ = scroll_ = true;
            opened_ms_ = now;
            io.InputQueueCharacters.resize(0);
        }
        if (open_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            Close();
            esc_held_ = true;
        }
        // Held until Esc is up again, or the game would see the same press.
        if (esc_held_ && !ImGui::IsKeyDown(ImGuiKey_Escape)) esc_held_ = false;
        const bool capture = open_ || esc_held_;
        g_captures.store(capture);
        if (capture) {
            ImGui::SetNextFrameWantCaptureKeyboard(true);
            ImGui::SetNextFrameWantCaptureMouse(true);
        }
        if (!blocked && (open_ || (now < popup_until_ms_ && !lines_.empty()))) DrawBox(io, now);
    }

 private:
    void Close() {
        if (!open_) return;
        open_ = focus_ = scroll_ = false;
        popup_until_ms_ = 0;
        std::memset(draft_, 0, sizeof(draft_));
    }

    void Forget() {
        Close();
        lines_.clear();
        popup_until_ms_ = 0;
    }

    void Add(Line line, int64_t now) {
        if (lines_.size() >= kHistory) lines_.pop_front();
        lines_.push_back(std::move(line));
        const int seconds = std::clamp<int>(Settings().online_chat_popup_seconds.Get(), 0, 60);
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

    void Receive(int64_t now, bool keep) {
        std::deque<Line> lines;
        std::deque<Line> notes;
        std::deque<std::string> says;
        std::deque<uint32_t> acked;
        {
            Incoming& in = In();
            std::lock_guard<std::mutex> lock(in.mutex);
            lines.swap(in.lines);
            acked.swap(in.acked);
            says.swap(in.says);
            if (keep) notes.swap(in.notes);
            while (!in.notes.empty() && now - in.notes.front().at > kNoteWaitMs) in.notes.pop_front();
        }
        for (const uint32_t id : acked) outbox_.Ack(id);
        for (std::string& text : says) {
            if (outbox_.Push({text, false})) own_notices_.insert(std::move(text));
        }
        if (keep) {
            for (Line& line : notes) AddNote(std::move(line), now);
            for (Line& line : lines) {
                if (muted_.count(line.name)) continue;
                std::string note = chat::CarNoticeNote(line.name, line.text);
                if (note.empty()) {
                    Add(std::move(line), now);
                } else if (const auto own = own_notices_.find(line.text); own != own_notices_.end()) {
                    own_notices_.erase(own);  // the player has a message box for it, and this would cover it
                } else {
                    AddNote({line.at, {}, std::move(note)}, now);
                }
            }
        }
        while (!lines_.empty() && now - lines_.front().at > kLineLifeMs) lines_.pop_front();
    }

    void Send(int64_t now) {
        const bool gave_up = outbox_.Tick(now, [this](uint32_t id, const Say& say) {
            const std::string& text = say.text;
            sending_typed_ = say.typed;
            uint8_t body[sizeof(chat::SendBody) + chat::kTextMax];
            const chat::SendBody head{id, static_cast<uint16_t>(text.size())};
            std::memcpy(body, &head, sizeof(head));
            std::memcpy(body + sizeof(head), text.data(), text.size());
            rex::xam::SendTitleMessage(chat::kChatSend, body, sizeof(head) + text.size());
        });
        if (gave_up && sending_typed_) Add({now, {}, "Message not delivered. This server may not have chat."}, now);
    }

    static int DropOpeningKey(ImGuiInputTextCallbackData* data) {
        const auto* self = static_cast<const ChatDialog*>(data->UserData);
        return NowMs() - self->opened_ms_ < kOpenKeyMs ? 1 : 0;
    }

    void DrawBox(ImGuiIO& io, int64_t now) {
        const float font = ImGui::GetFontSize();
        const float w = std::min(io.DisplaySize.x - 32.0f, std::max(font * 22.0f, io.DisplaySize.x * 0.32f));
        const float full = std::min(io.DisplaySize.y - 32.0f, std::max(font * 12.0f, io.DisplaySize.y * 0.34f));
        const float height = open_ ? full : std::min(full, std::max(font * 7.0f, full * 0.5f));
        // Left edge, under the game's own HUD text; both sizes keep the same anchor.
        const float y = 16.0f + (io.DisplaySize.y - 32.0f - full) * 0.62f + (full - height) * 0.62f;
        ImGui::SetNextWindowPos(ImVec2(16.0f, y));
        ImGui::SetNextWindowSize(ImVec2(w, height));
        ImGui::SetNextWindowBgAlpha(0.85f);
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav;
        if (!open_) flags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing;
        if (ImGui::Begin("##larecomp_chat", nullptr, flags)) {
            ImGui::TextColored(mcla::ui::kColorYellow, "LOBBY CHAT");
            ImGui::SameLine();
            if (open_) {
                ImGui::TextDisabled("Enter sends, Esc closes, click a name to mute");
            } else {
                ImGui::TextDisabled("%s to reply", mcla::ui::BindText("chat", "chat key").c_str());
            }
            ImGui::Separator();
            const float footer = open_ ? -ImGui::GetFrameHeightWithSpacing() : 0.0f;
            if (ImGui::BeginChild("##lines", ImVec2(0.0f, footer), ImGuiChildFlags_None,
                                  open_ ? 0 : ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoScrollbar)) {
                const bool at_end = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 3.0f;
                if (lines_.empty()) ImGui::TextDisabled("Send a message to everyone in this lobby.");
                const size_t first = !open_ && lines_.size() > 4 ? lines_.size() - 4 : 0;
                for (size_t i = first; i < lines_.size(); ++i) DrawLine(lines_[i], static_cast<int>(i));
                if (!open_ || focus_ || (scroll_ && at_end)) ImGui::SetScrollHereY(1.0f);
                scroll_ = false;
            }
            ImGui::EndChild();
            if (open_) DrawInput(now);
        }
        ImGui::End();
    }

    void DrawLine(const Line& line, int index) {
        if (line.name.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(mcla::ui::kColorWarn, "%s", line.text.c_str());
            ImGui::PopTextWrapPos();
            return;
        }
        const bool muted = muted_.count(line.name) != 0;
        ImGui::PushID(index);
        ImGui::TextColored(mcla::ui::kColorYellow, "%s", line.name.c_str());
        if (open_ && ImGui::IsItemHovered()) ImGui::SetTooltip(muted ? "Unmute" : "Mute");
        if (open_ && ImGui::IsItemClicked()) {
            if (muted) {
                muted_.erase(line.name);
            } else {
                muted_.insert(line.name);
            }
        }
        ImGui::PopID();
        ImGui::SameLine();
        ImGui::PushTextWrapPos(0.0f);
        if (muted) {
            ImGui::TextDisabled("(muted)");
        } else {
            ImGui::TextUnformatted(line.text.c_str());
        }
        ImGui::PopTextWrapPos();
    }

    void DrawInput(int64_t) {
        if (focus_) {
            ImGui::SetKeyboardFocusHere();
            focus_ = false;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##say", "Message everyone", draft_, sizeof(draft_),
                                     ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCharFilter,
                                     &DropOpeningKey, this)) {
            // A full queue keeps the draft for another try.
            if (chat::ValidText(draft_) && outbox_.Push({draft_})) std::memset(draft_, 0, sizeof(draft_));
            focus_ = true;
        }
    }

    chat::Outbox<Say> outbox_;
    bool sending_typed_ = true;  // the line in flight
    std::deque<Line> lines_;
    std::set<std::string> muted_;
    std::multiset<std::string> own_notices_;  // sent, and not back from the relay yet
    char draft_[chat::kTextMax + 1] = {};
    bool open_ = false;
    bool focus_ = false;
    bool scroll_ = false;
    bool esc_held_ = false;
    int64_t opened_ms_ = 0;
    int64_t popup_until_ms_ = 0;
    int64_t session_seen_ms_ = -kSessionGoneMs;
};

}  // namespace

void StartChat(rex::ui::IUISystem& ui) { ui.AddDialog(std::make_unique<ChatDialog>()); }

void ChatKeyPressed() { g_open_asked.store(true); }

bool ChatCapturesInput() { return g_captures.load(std::memory_order_relaxed); }

void ChatNote(std::string text) {
    Incoming& in = In();
    std::lock_guard<std::mutex> lock(in.mutex);
    if (in.notes.size() < chat::kQueueMax) in.notes.push_back({NowMs(), {}, std::move(text)});
}

void ChatCarNotice(const std::string& text) {
    const std::string line = std::string(chat::kCarNotice) + text.substr(0, chat::kTextMax - chat::kCarNotice.size());
    if (!chat::ValidText(line)) return;
    Incoming& in = In();
    std::lock_guard<std::mutex> lock(in.mutex);
    if (in.says.size() < chat::kQueueMax) in.says.push_back(line);
}

}  // namespace larecomp

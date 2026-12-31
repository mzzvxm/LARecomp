// SPDX-License-Identifier: GPL-3.0-only
#include "vote_kick.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/path_settings.h>
#include <rex/ui/ui_system.h>
#include <rex/xam/title_channel.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "profile/larecomp_profile_store.h"
#include "mc_engine/modloader/modsbrowser/mod_browser_ui.h"
#include "mc_engine/online/car_market/car_market.h"
#include "mc_engine/online/chat/chat.h"
#include "mc_engine/online/online_common.h"
#include "mc_engine/online/online_toast.h"
#include "mc_engine/online/protocol/car_market_protocol.h"
#include "mc_engine/online/protocol/vote_protocol.h"
#include "mc_engine/online/online_speak_live.h"
#include "mc_engine/online/system_link.h"
#include "vote_session.h"
#include "mc_engine/ui/gamepad.h"
#include "mc_engine/ui/hub.h"
#include "mc_engine/ui/settings.h"
#include "settings/larecomp_settings.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"

namespace larecomp::vote_kick {
namespace {

constexpr int64_t kRosterEveryMs = 2000;
constexpr int64_t kSilentMs = 6500;       // no list for this long: the server has no votes
constexpr int64_t kResendMs = 500;
constexpr int kStartTries = 8;
constexpr int64_t kVoteStaleMs = 3000;    // the relay repeats an open vote every second
constexpr int64_t kPadHoldMs = 700;
constexpr int64_t kKeptOutEveryMs = 15000;
constexpr int64_t kListGoneMs = 500;      // the game's player list is off the screen
constexpr uint16_t kPadUp = 0x0001, kPadDown = 0x0002;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// What the receive thread leaves for the UI thread.
uint32_t CurrentRoom() {
    return larecomp::online::VotesEnabled() ? session.Current() : 0;
}

struct Messages {
    uint32_t generation = 0;
    std::optional<std::vector<vote::RosterEntry>> roster;
    std::optional<vote::AnswerTell> answer;
    std::optional<vote::VoteTell> vote;
    std::deque<vote::NoticeTell> notices;
};
struct Incoming : Messages {
    std::mutex mutex;
};
Incoming& In() {
    static Incoming* in = new Incoming();  // the receive thread may outlive the statics
    return *in;
}

std::atomic<bool> g_open{false};
RoomAction g_leave;  // the game's own number for why it leaves, 0 = stay

// The game's own player list, on the game's thread.
std::atomic<int64_t> g_list_at{INT64_MIN / 2};  // when it was last on screen
RoomAction g_call_on;              // the player it calls a vote on, 0 = none
bool ListShown() { return NowMs() - g_list_at.load(std::memory_order_relaxed) < kListGoneMs; }
struct Votable {
    uint32_t room = 0;
    std::mutex mutex;
    std::vector<uint32_t> vips;
};
Votable& CanBeVoted() {
    static Votable* votable = new Votable();
    return *votable;
}

template <class T>
void Send(uint32_t room, const T& ask) {
    // No votes on a server shared with the released games: they can neither vote nor be told of one.
    if (!room || room != CurrentRoom()) return;
    rex::xam::SendTitleMessage(vote::kFromGame, &ask, sizeof(ask));
}

std::string Wait(uint32_t seconds) {
    if (seconds < 90) return std::to_string(seconds) + " s";
    const uint32_t minutes = (seconds + 59) / 60;
    if (minutes < 120) return std::to_string(minutes) + " min";
    if (minutes < 48 * 60) return std::to_string((minutes + 59) / 60) + " hours";
    return std::to_string((minutes + 24 * 60 - 1) / (24 * 60)) + " days";
}

// The one state of the votes, on the UI thread: the panel's dialog runs it every
// frame, and the tab reads it and asks through it.
class Votes {
 public:
    std::vector<vote::RosterEntry> roster;
    uint32_t room = 0;
    vote::VoteTell now{};
    int64_t vote_at = 0;  // when `now` arrived, 0 = none
    int choice = 0;       // 1 yes, -1 no, for vote `now`
    std::string said;

    bool Showing() const { return room && room == CurrentRoom() && vote_at && NowMs() - vote_at < kVoteStaleMs; }
    bool Open() const { return Showing() && now.phase == uint8_t(vote::Phase::kOpen); }
    bool CanVote() const { return Open() && now.role == uint8_t(vote::Role::kVoter) && !choice; }
    int64_t LeftMs() const { return std::max<int64_t>(0, int64_t(now.left_ms) - (NowMs() - vote_at)); }

    void Cast(bool yes) {
        if (!CanVote()) return;
        choice = yes ? 1 : -1;
        cast_next_ = 0;
    }

    void Start(uint32_t vip, const std::string& name, bool from_list = false) {
        if (!room || room != CurrentRoom()) return;
        from_list_ = from_list;
        start_.nonce = start_.nonce ? start_.nonce + 1 : uint32_t(std::time(nullptr)) | 1u;
        start_.target_vip = vip;
        start_tries_ = kStartTries;
        start_next_ = 0;
        said = "Calling a vote to kick " + name + "...";
    }

    // The ROOM tab is open.
    void Watch(bool on) {
        if (on) said.clear();
        tab_ = on;
        KeepRoster(NowMs());
    }
    bool Silent() const { return NowMs() - roster_at_ > kSilentMs; }
    bool Waiting() const { return roster_at_ == watch_from_ && !Silent(); }

    void Tick() {
        const int64_t t = NowMs();
        const auto generation = session.Generation();
        const auto current = CurrentRoom();
        if (generation_ != generation || room != current) {
            const bool tab = tab_;
            *this = Votes{};
            tab_ = tab;
            generation_ = generation;
            room = current;
        }
        Receive(t);
        if (!room) return;
        KeepRoster(t);
        if (const uint32_t vip = g_call_on.Take(room); vip && !Open()) {
            for (const vote::RosterEntry& e : roster)
                if (e.vip == vip) Start(vip, vote::CleanName(e.name), true);
        }
        if (SystemLinkSessionUp() && t >= here_next_) {
            here_next_ = t + vote::kHereEveryMs;
            Send(room, vote::HereAsk{});
        }
        if (watching_ && SystemLinkSessionUp() && t >= roster_next_) {
            roster_next_ = t + kRosterEveryMs;
            Send(room, vote::RosterAsk{});
        }
        if (!SystemLinkSessionUp()) roster.clear(), roster_at_ = watch_from_ = t;
        if (start_tries_ && t >= start_next_) {
            start_next_ = t + kResendMs;
            if (--start_tries_)
                Send(room, start_);
            else
                Answer("No answer. This server may not have votes to kick.", false);
        }
        if (choice && Open() && now.role == uint8_t(vote::Role::kVoter) && t >= cast_next_) {
            cast_next_ = t + kResendMs;
            vote::CastAsk ask;
            ask.vote = now.vote;
            ask.yes = choice > 0;
            Send(room, ask);
        }
        std::vector<uint32_t> vips;
        if (!Open() && !start_tries_)
            for (const vote::RosterEntry& e : roster)
                if (!(e.flags & vote::kRosterYou)) vips.push_back(e.vip);
        std::lock_guard<std::mutex> lock(CanBeVoted().mutex);
        CanBeVoted().room = room;
        CanBeVoted().vips.swap(vips);
    }

 private:
    // The list of players is asked for while the tab or the game's own list shows.
    void KeepRoster(int64_t t) {
        const bool on = tab_ || ListShown();
        if (on != watching_) roster.clear(), roster_at_ = watch_from_ = t, roster_next_ = 0;
        watching_ = on;
    }

    // The tab shows the words. The game's list has no place for them; a vote that began shows itself.
    void Answer(const std::string& words, bool started) {
        said = words;
        if (from_list_ && !started) OnlineToastNotice(words.c_str());
    }

    void Receive(int64_t t) {
        std::optional<std::vector<vote::RosterEntry>> list;
        std::optional<vote::AnswerTell> answer;
        std::optional<vote::VoteTell> vote;
        std::deque<vote::NoticeTell> notices;
        {
            Incoming& in = In();
            std::lock_guard<std::mutex> lock(in.mutex);
            if (in.generation != generation_ || session.Generation() != generation_) return;
            list.swap(in.roster);
            answer.swap(in.answer);
            vote.swap(in.vote);
            notices.swap(in.notices);
        }
        if (!larecomp::online::VotesEnabled()) {
            roster.clear();
            vote_at = 0;
            start_tries_ = 0;
            choice = 0;
            return;
        }
        if (list) roster = std::move(*list), roster_at_ = t;
        if (answer && start_tries_ && answer->nonce == start_.nonce) {
            start_tries_ = 0;
            Answer(Words(*answer), vote::Answer(answer->answer) == vote::Answer::kStarted);
        }
        if (vote) {
            if (!vote_at || vote->vote != now.vote) choice = 0;
            now = *vote;
            vote_at = t;
        }
        for (const vote::NoticeTell& n : notices) Notice(n, t);
    }

    static std::string Words(const vote::AnswerTell& a) {
        switch (vote::Answer(a.answer)) {
            case vote::Answer::kStarted: return "Vote started.";
            case vote::Answer::kTooFew: return "A vote needs at least three players in the room.";
            case vote::Answer::kBusy: return "This room is already voting.";
            case vote::Answer::kCallerWait: return "You called a vote already. Wait " + Wait(a.wait_sec) + ".";
            case vote::Answer::kTargetWait:
                return "A vote on this player just ended. Wait " + Wait(a.wait_sec) + ".";
            case vote::Answer::kGone: return "That player is not in your room anymore.";
            case vote::Answer::kNoVoters: return "Nobody else here can vote. Their games need an update.";
        }
        return "The server refused the vote.";
    }

    // The relay repeats a notice until it is heeded; the player reads it once.
    void Notice(const vote::NoticeTell& n, int64_t t) {
        const auto reason = vote::Reason(n.reason);
        const auto [last, first] = noticed_.try_emplace({n.id, n.reason}, t);
        if (!first && (reason != vote::Reason::kKeptOut || t - last->second < kKeptOutEveryMs)) return;
        last->second = t;
        const std::string back = n.left_sec ? " You can come back in " + Wait(n.left_sec) + "." : "";
        std::string text;
        uint32_t leave = 0;
        switch (reason) {
            case vote::Reason::kVotedOut:
                text = "The room voted to kick you." + back;
                leave = 3;
                noticed_[{n.id, uint8_t(vote::Reason::kKeptOut)}] = t;  // which it already says
                break;
            case vote::Reason::kKeptOut: text = "That room voted to kick you." + back; break;
            case vote::Reason::kRelayKick:
                text = "You were kicked from this server." + back;
                leave = 3;
                break;
            case vote::Reason::kRelayBan:
                text = "You are banned from this server." + back;
                leave = 4;
                break;
            default: return;
        }
        LARECOMP_APP_INFO("[vote] {}", text);
        OnlineToastNotice(text.c_str());
        if (leave && room) g_leave.Queue(room, leave);
    }

    uint32_t generation_ = 0;
    vote::StartAsk start_;
    int start_tries_ = 0;
    int64_t start_next_ = 0, cast_next_ = 0;
    bool watching_ = false, tab_ = false, from_list_ = false;
    int64_t roster_next_ = 0, roster_at_ = 0, watch_from_ = 0, here_next_ = 0;
    std::map<std::pair<uint32_t, uint8_t>, int64_t> noticed_;
};

Votes& State() {
    static Votes* votes = new Votes();
    return *votes;
}

// The vote itself, over the game: it takes no focus and no mouse.
class VotePanel final : public mcla::ui::PanelDialog {
 protected:
    void OnDraw(ImGuiIO& io) override {
        Votes& votes = State();
        votes.Tick();
        if (!votes.Showing()) {
            LetPadsGo();
            return;
        }
        ReadChoice(io, votes);
        if (g_open.load()) return;  // the tab shows the same vote

        const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.8f, 2.0f);
        ImGui::PushFont(nullptr, 20.0f * scale);
        const float width = 400.0f * scale;
        if (ListShown())  // below the game's list of players, not over the names
            ImGui::SetNextWindowPos(ImVec2(16.0f, io.DisplaySize.y - 12.0f), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
        else
            ImGui::SetNextWindowPos(ImVec2(16.0f, io.DisplaySize.y * 0.22f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, io.DisplaySize.y));
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                                       ImGuiWindowFlags_AlwaysAutoResize;
        if (mcla::ui::BeginPanel("##larecomp_vote", "VOTE", mcla::ui::PanelIcon::kAlert, flags, {}, 22.0f * scale))
            Body(votes);
        mcla::ui::EndPanel();
        ImGui::PopFont();
    }

 private:
    static void Body(const Votes& votes) {
        const vote::VoteTell& v = votes.now;
        const std::string target = vote::CleanName(v.target);
        ImGui::TextDisabled("%s called a vote", vote::CleanName(v.caller).c_str());
        if (v.phase == uint8_t(vote::Phase::kPassed)) {
            ImGui::TextColored(mcla::ui::kColorGood, "VOTE PASSED");
            ImGui::TextWrapped("%s", (v.role == uint8_t(vote::Role::kTarget) ? "You are being kicked."
                                                                             : target + " is being kicked.").c_str());
            return;
        }
        if (v.phase == uint8_t(vote::Phase::kFailed)) {
            ImGui::TextColored(mcla::ui::kColorBad, "VOTE FAILED");
            ImGui::TextWrapped("Not enough players voted yes.");
            return;
        }
        ImGui::TextWrapped("%s", ("Kick player: " + target + "?").c_str());
        ImGui::Separator();
        const int mine = votes.choice ? votes.choice
                         : v.role == uint8_t(vote::Role::kSaidYes) ? 1
                         : v.role == uint8_t(vote::Role::kSaidNo)  ? -1
                                                                  : 0;
        Side("F1", "YES", v.yes, mcla::ui::kColorGood, mine > 0);
        Side("F2", "NO", v.no, mcla::ui::kColorBad, mine < 0);
        ImGui::ProgressBar(std::min(1.0f, float(votes.LeftMs()) / 15000.0f), ImVec2(-1.0f, 4.0f), "");
        if (v.role == uint8_t(vote::Role::kTarget))
            ImGui::TextDisabled("This vote is about you.");
        else if (v.role == uint8_t(vote::Role::kWatcher))
            ImGui::TextDisabled("You joined after the vote began.");
        else
            ImGui::TextDisabled("%d yes needed", int(v.needed));
        if (votes.CanVote()) {
            ImGui::TextDisabled("Controller: hold");
            ImGui::SameLine();
            if (!mcla::ui::PadButtonImage(mcla::ui::kPadDpad, ImGui::GetTextLineHeight() * 1.4f)) ImGui::TextDisabled("D-pad");
            ImGui::SameLine();
            ImGui::TextDisabled("up or down");
        }
    }

    static void Side(const char* key, const char* word, int count, const ImVec4& color, bool mine) {
        ImGui::TextDisabled("%s", key);
        ImGui::SameLine(0.0f, ImGui::GetFontSize() * 0.7f);
        ImGui::TextColored(color, "%s", word);
        if (mine) {
            ImGui::SameLine();
            ImGui::TextUnformatted("(your vote)");
        }
        char number[8];
        std::snprintf(number, sizeof(number), "%d", count);
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(number).x);
        ImGui::TextUnformatted(number);
    }

    void ReadChoice(const ImGuiIO& io, Votes& votes) {
        if (!votes.CanVote()) {
            LetPadsGo();
            return;
        }
        if (!io.WantTextInput) {
            if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) votes.Cast(true);
            if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) votes.Cast(false);
        }
        // An open window has the pads, and walks its rows with the same D-pad. So does the game's player list.
        if (hub::OpenTab() >= 0 || ListShown()) {
            held_ = 0;
            return;
        }
        pads_ = true;
        const uint16_t dpad = mcla::ui::ReadOverlayPads().buttons & (kPadUp | kPadDown);
        if (dpad != held_) {
            held_ = dpad;
            held_since_ = NowMs();
        }
        if ((held_ == kPadUp || held_ == kPadDown) && NowMs() - held_since_ >= kPadHoldMs) votes.Cast(held_ == kPadUp);
    }

    void LetPadsGo() {
        held_ = 0;
        if (!std::exchange(pads_, false) || hub::OpenTab() >= 0) return;
        mcla::ui::ReleaseOverlayPads();
    }

    bool pads_ = false;
    uint16_t held_ = 0;
    int64_t held_since_ = 0;
};

class RoomDialog;
RoomDialog* g_dialog = nullptr;

class RoomDialog final : public mcla::ui::PanelDialog {
 public:
    explicit RoomDialog(rex::ui::IUISystem& ui) : ui_(&ui) {
        g_dialog = this;
        hub::Register(hub::kRoom, {[] { if (g_dialog) g_dialog->Open(); },
                                   [] { if (g_dialog) g_dialog->Shut(); },
                                   [] { return g_open.load(); }});
    }
    ~RoomDialog() override {
        g_dialog = nullptr;
        g_open.store(false);
        pad_block_.Set(false);
    }

 protected:
    void OnDraw(ImGuiIO& io) override {
        if (!g_open.load()) return;
        bool b_pressed = false;
        if (FeedBrowserGamepad(io, &b_pressed)) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;

        hub::PlaceWindow(io);
        const mcla::ui::Prompt prompts[] = {
            {"CLOSE", mcla::ui::CloseKeyLabel("room window"), mcla::ui::kPromptBack, mcla::ui::kPadB}};
        ImGui::PushFont(nullptr, 18.0f);
        const bool panel = mcla::ui::BeginPanel(hub::kWindowId, hub::kTitle, mcla::ui::PanelIcon::kInfo,
                                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                                    ImGuiWindowFlags_NoScrollWithMouse,
                                                prompts);
        if (panel) {
            hub::TabStrip(hub::kRoom);
            const float height = ImGui::GetContentRegionAvail().y - mcla::ui::PanelBottomReserve();
            if (hub::BeginColumn("##room_body", 720.0f, height)) {
                if (first_frame_) ImGui::SetWindowFocus();
                first_frame_ = false;
                Body(State());
            }
            ImGui::EndChild();
        }
        const bool close_clicked = mcla::ui::EndPanel() == 0;
        ImGui::PopFont();
        if (hub::CloseKeyPressed() || close_clicked || b_pressed || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            Shut();
        else
            hub::Apply();
    }

 private:
    void Open() {
        if (g_open.exchange(true)) return;
        pad_block_.Set(true);
        first_frame_ = true;
        picked_ = 0;
        buy_vip_ = 0;
        car_market::ClearSaid();
        State().Watch(true);
    }

    void Shut() {
        if (!g_open.exchange(false)) return;
        State().Watch(false);
        pad_block_.Set(false);
        auto& io = ui_->GetImGuiIO();
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ReleaseBrowserGamepad();
    }

    static void Dim(const char* text) {
        ImGui::PushStyleColor(ImGuiCol_Text, mcla::ui::kColorTextDim);
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
    }

    void Body(Votes& votes) {
        if (picked_room_ != votes.room) picked_ = 0, picked_room_ = votes.room;
        if (votes.room != CurrentRoom()) return;
        if (!SystemLinkOnlineConnected() || !SystemLinkSessionUp()) {
            Dim("You are not in a room. Join or host one to see its players here.");
            return;
        }
        if (!larecomp::online::VotesEnabled()) {
            Dim("Votes to kick are unavailable while this server accepts older games.");
            return;
        }
        if (votes.Open()) Ballot(votes);
        car_market::Shown();
        SaleRow();
        if (votes.roster.empty()) {
            Dim(votes.Silent() ? "This server does not have votes to kick."
                : votes.Waiting() ? "Asking the server who is here..."
                                  : "Nobody else is here yet.");
            return;
        }
        ImGui::TextColored(mcla::ui::kColorYellow, "PLAYERS IN THIS ROOM (%d)", int(votes.roster.size()));
        for (const vote::RosterEntry& e : votes.roster) Row(votes, e);
        ImGui::Separator();
        if (!votes.said.empty()) ImGui::TextWrapped("%s", votes.said.c_str());
        if (const std::string said = car_market::Said(); !said.empty()) ImGui::TextWrapped("%s", said.c_str());
        Dim("Players show up here after 30 seconds in the room.");
        Dim("A kick needs a yes from more than half of the other players who can vote. The player leaves this room and cannot "
            "come back to it for 15 minutes.");
    }

    // Who may buy the car this player drives.
    static void SaleRow() {
        const std::string now = larecomp::settings::online_car_sale.Get();
        const int at = now == "everyone" ? 2 : now == "friends" ? 1 : 0;
        constexpr const char* kValues[] = {"off", "friends", "everyone"};
        constexpr const char* kLabels[] = {"Nobody", "Friends", "Everyone"};
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Who can buy a copy of my car");
        for (int i = 0; i < 3; ++i) {
            ImGui::SameLine();
            if (ImGui::RadioButton(kLabels[i], at == i) && at != i) {
                cvar::SetFlagByName("online_car_sale", kValues[i]);
                if (!profiles::EditConfig(rex::GetPathSettings().config_file.Get(), {{"online_car_sale", kValues[i]}}))
                    LARECOMP_APP_WARN("[car-market] could not save who may buy the car");
            }
        }
        Dim("You keep your car and earn $10,000 for each copy sold. The buyer pays the Rate My Ride price, and the copy comes "
            "without performance parts.");
        ImGui::Separator();
    }

    static void Ballot(Votes& votes) {
        ImGui::TextWrapped("%s", ("Kick player: " + vote::CleanName(votes.now.target) + "?").c_str());
        ImGui::Text("%d yes, %d no, %d yes needed, %d s left", int(votes.now.yes), int(votes.now.no),
                    int(votes.now.needed), int((votes.LeftMs() + 999) / 1000));
        if (votes.CanVote()) {
            if (ImGui::Button("Yes, kick")) votes.Cast(true);
            ImGui::SameLine();
            if (ImGui::Button("No")) votes.Cast(false);
        }
        ImGui::Separator();
    }

    void Row(Votes& votes, const vote::RosterEntry& e) {
        const std::string name = vote::CleanName(e.name);
        const bool you = e.flags & vote::kRosterYou, host = e.flags & vote::kRosterHost;
        ImGui::PushID(int(e.vip));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name.c_str());
        if (you || host) {
            ImGui::SameLine();
            ImGui::TextColored(mcla::ui::kColorCyan, you && host ? "you, host" : you ? "you" : "host");
        }
        if (!you) {
            // Two presses, on the same spot, so no player is put to a vote by a slip.
            const bool sure = picked_ == e.vip;
            const char* label = sure ? "Press again to vote###kick" : "Vote to kick###kick";
            const float width = ImGui::CalcTextSize("Press again to vote").x + ImGui::GetStyle().FramePadding.x * 2.0f;
            BuyButton(e.vip, ImGui::GetContentRegionMax().x - width - ImGui::GetStyle().ItemSpacing.x);
            ImGui::SameLine(ImGui::GetContentRegionMax().x - width);
            ImGui::BeginDisabled(votes.Open());
            if (ImGui::Button(label, ImVec2(width, 0.0f))) {
                if (sure) votes.Start(e.vip, name);
                picked_ = sure ? 0 : e.vip;
            }
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }

    // Two presses as well, and the second one only counts for the car and the price of the first.
    void BuyButton(uint32_t vip, float right) {
        const auto item = car_market::ForSale(vip);
        if (!item) return;
        const bool can = item->block == car_market::Block::kNone;
        const bool sure = can && buy_vip_ == vip && buy_car_ == item->car;
        const std::string price = item->price ? " (" + car_market::Money(item->price) + ")" : "";
        const std::string label = (sure ? "Press again to buy" : "Buy car") + price + "###buy";
        const float width = ImGui::CalcTextSize(("Press again to buy" + price).c_str()).x +
                            ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SameLine(right - width);
        ImGui::BeginDisabled(!can || car_market::Busy());
        if (ImGui::Button(label.c_str(), ImVec2(width, 0.0f))) {
            if (sure) car_market::Buy(vip, item->car);
            buy_vip_ = sure ? 0 : vip;
            buy_car_ = item->car;
        }
        ImGui::EndDisabled();
        if (!can && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", car_market::Why(item->block));
    }

    uint32_t buy_vip_ = 0;
    uint64_t buy_car_ = 0;
    rex::ui::IUISystem* ui_;
    mcla::ui::InputBlock pad_block_;
    bool first_frame_ = false;
    uint32_t picked_ = 0, picked_room_ = 0;
};

}  // namespace

void StartVoteKick(rex::ui::IUISystem& ui) {
    if (g_dialog) return;
    ui.AddDialog(std::make_unique<VotePanel>());
    ui.AddDialog(std::make_unique<RoomDialog>(ui));
}

void OnTitleMessage(const uint8_t* body, size_t len) {
    if (market::IsMarket(body, len)) return car_market::OnTitleMessage(body, len);
    const auto generation = session.Generation();
    if (!len || !larecomp::online::VotesEnabled()) return;
    // The relay may tell us about a server kick or ban before we enter a room.
    if (!(generation & 1) && body[0] != uint8_t(vote::Tell::kNotice)) return;
    Incoming& in = In();
    std::lock_guard<std::mutex> lock(in.mutex);
    if (generation != session.Generation()) return;
    if (in.generation != generation) static_cast<Messages&>(in) = Messages{generation};
    switch (vote::Tell(body[0])) {
        case vote::Tell::kRoster: {
            vote::RosterHead head;
            if (len < sizeof(head)) return;
            std::memcpy(&head, body, sizeof(head));
            if (head.count > vote::kRosterMax || len != sizeof(head) + head.count * sizeof(vote::RosterEntry)) return;
            std::vector<vote::RosterEntry> list(head.count);
            if (head.count) std::memcpy(list.data(), body + sizeof(head), len - sizeof(head));
            in.roster = std::move(list);
            return;
        }
        case vote::Tell::kAnswer: {
            vote::AnswerTell answer;
            if (vote::Read(body, len, answer)) in.answer = answer;
            return;
        }
        case vote::Tell::kVote: {
            vote::VoteTell vote;
            if (vote::Read(body, len, vote)) in.vote = vote;
            return;
        }
        case vote::Tell::kNotice: {
            vote::NoticeTell notice;
            if (!vote::Read(body, len, notice) || in.notices.size() >= 8) return;
            if (session.AcceptNotice(vote::Reason(notice.reason), notice.id)) in.notices.push_back(notice);
            return;
        }
    }
}

void GuestTick() {
    const auto room = CurrentRoom();
    const uint32_t reason = g_leave.Take(room);
    if (!reason || !SystemLinkSessionUp()) return;
    // The game's own answer to a kick (3) or a ban (4) from a host: its message, then out of the session.
    constexpr uint32_t kNetManager = 0x8286F1D8, kLostConnection = 0x8226C5B0;
    auto* mem = larecomp::guest::AddressSpace();
    auto* rt = REX_RUNTIME();
    PPCFunc* fn = rt ? rt->FindFunction(kLostConnection).value_or(nullptr) : nullptr;
    const uint32_t manager = mem ? GuestRead32(mem, kNetManager) : 0;
    if (!fn || !IsGuestPtr(manager) || room != CurrentRoom()) return;
    LARECOMP_APP_INFO("[vote] leaving the room (reason {})", reason);
    larecomp::guest::Call<uint32_t>(fn, manager, reason);
}

bool TakesVoteKeys() { return State().Open() && State().now.role <= uint8_t(vote::Role::kSaidNo); }

void PlayerListShown() { g_list_at.store(NowMs(), std::memory_order_relaxed); }

bool CanCallVoteOn(uint32_t vip) {
    std::lock_guard<std::mutex> lock(CanBeVoted().mutex);
    const auto& vips = CanBeVoted().vips;
    return CanBeVoted().room == CurrentRoom() && vip && std::find(vips.begin(), vips.end(), vip) != vips.end();
}

void CallVoteOn(uint32_t vip) {
    const auto room = CurrentRoom();
    if (room && CanCallVoteOn(vip)) g_call_on.Queue(room, vip);
}

bool RoomCapturesInput() { return g_open.load(std::memory_order_relaxed); }

}  // namespace larecomp::vote_kick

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
#include <rex/ui/ui_system.h>
#include <rex/xam/title_channel.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/online/online_common.h"
#include "mc_engine/online/online_toast.h"
#include "mc_engine/online/protocol/vote_protocol.h"
#include "mc_engine/online/system_link.h"
#include "mc_engine/ui/gamepad.h"
#include "mc_engine/ui/hub.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"

namespace larecomp::vote_kick {
namespace {

constexpr int64_t kResendMs = 500;
constexpr int64_t kVoteStaleMs = 3000;    // the relay repeats an open vote every second
constexpr int64_t kPadHoldMs = 700;
constexpr int64_t kKeptOutEveryMs = 15000;
constexpr uint16_t kPadUp = 0x0001, kPadDown = 0x0002;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// What the receive thread leaves for the UI thread.
struct Incoming {
    std::mutex mutex;
    std::optional<vote::VoteTell> vote;
    std::deque<vote::NoticeTell> notices;
};
Incoming& In() {
    static Incoming* in = new Incoming();  // the receive thread may outlive the statics
    return *in;
}

std::atomic<uint32_t> g_leave{0};  // the game's own number for why it leaves, 0 = stay

template <class T>
void Send(const T& ask) {
    rex::xam::SendTitleMessage(vote::kFromGame, &ask, sizeof(ask));
}

std::string Wait(uint32_t seconds) {
    if (seconds < 90) return std::to_string(seconds) + " s";
    const uint32_t minutes = (seconds + 59) / 60;
    if (minutes < 120) return std::to_string(minutes) + " min";
    if (minutes < 48 * 60) return std::to_string((minutes + 59) / 60) + " hours";
    return std::to_string((minutes + 24 * 60 - 1) / (24 * 60)) + " days";
}

// The one state of the votes, on the UI thread: the panel's dialog runs it every frame.
class Votes {
 public:
    vote::VoteTell now{};
    int64_t vote_at = 0;  // when `now` arrived, 0 = none
    int choice = 0;       // 1 yes, -1 no, for vote `now`

    bool Showing() const { return vote_at && NowMs() - vote_at < kVoteStaleMs; }
    bool Open() const { return Showing() && now.phase == uint8_t(vote::Phase::kOpen); }
    bool CanVote() const { return Open() && now.role == uint8_t(vote::Role::kVoter) && !choice; }
    int64_t LeftMs() const { return std::max<int64_t>(0, int64_t(now.left_ms) - (NowMs() - vote_at)); }

    void Cast(bool yes) {
        if (!CanVote()) return;
        choice = yes ? 1 : -1;
        cast_next_ = 0;
    }

    void Tick() {
        const int64_t t = NowMs();
        Receive(t);
        if (choice && Open() && now.role == uint8_t(vote::Role::kVoter) && t >= cast_next_) {
            cast_next_ = t + kResendMs;
            vote::CastAsk ask;
            ask.vote = now.vote;
            ask.yes = choice > 0;
            Send(ask);
        }
    }

 private:
    void Receive(int64_t t) {
        std::optional<vote::VoteTell> vote;
        std::deque<vote::NoticeTell> notices;
        {
            Incoming& in = In();
            std::lock_guard<std::mutex> lock(in.mutex);
            vote.swap(in.vote);
            notices.swap(in.notices);
        }
        if (vote) {
            if (!vote_at || vote->vote != now.vote) choice = 0;
            now = *vote;
            vote_at = t;
        }
        for (const vote::NoticeTell& n : notices) Notice(n, t);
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
                text = "You are banned from this server.";
                leave = 4;
                break;
            default: return;
        }
        LARECOMP_APP_INFO("[vote] {}", text);
        OnlineToastNotice(text.c_str());
        if (leave) g_leave.store(leave);
    }

    int64_t cast_next_ = 0;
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

        const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.8f, 2.0f);
        ImGui::PushFont(nullptr, 20.0f * scale);
        const float width = 400.0f * scale;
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
        if (votes.CanVote()) ImGui::TextDisabled("Controller: hold D-pad up or down");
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
        // An open window has the pads, and walks its rows with the same D-pad.
        if (hub::OpenTab() >= 0) {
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

}  // namespace

void StartVoteKick(rex::ui::IUISystem& ui) {
    ui.AddDialog(std::make_unique<VotePanel>());
}

void OnTitleMessage(const uint8_t* body, size_t len) {
    if (!len) return;
    Incoming& in = In();
    std::lock_guard<std::mutex> lock(in.mutex);
    switch (vote::Tell(body[0])) {
        case vote::Tell::kVote: {
            vote::VoteTell vote;
            if (vote::Read(body, len, vote)) in.vote = vote;
            return;
        }
        case vote::Tell::kNotice: {
            vote::NoticeTell notice;
            if (vote::Read(body, len, notice) && in.notices.size() < 8) in.notices.push_back(notice);
            return;
        }
        default: return;
    }
}

void GuestTick() {
    if (!g_leave.load(std::memory_order_relaxed)) return;
    const uint32_t reason = g_leave.exchange(0);
    if (!reason || !SystemLinkSessionUp()) return;
    // The game's own answer to a kick (3) or a ban (4) from a host: its message, then out of the session.
    constexpr uint32_t kNetManager = 0x8286F1D8, kLostConnection = 0x8226C5B0;
    auto* mem = larecomp::guest::AddressSpace();
    auto* rt = REX_RUNTIME();
    PPCFunc* fn = rt ? rt->FindFunction(kLostConnection).value_or(nullptr) : nullptr;
    const uint32_t manager = mem ? GuestRead32(mem, kNetManager) : 0;
    if (!fn || !IsGuestPtr(manager)) return;
    LARECOMP_APP_INFO("[vote] leaving the room (reason {})", reason);
    larecomp::guest::Call<uint32_t>(fn, manager, reason);
}

bool TakesVoteKeys() { return State().Open() && State().now.role <= uint8_t(vote::Role::kSaidNo); }

}  // namespace larecomp::vote_kick

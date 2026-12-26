// SPDX-License-Identifier: GPL-3.0-only
#include "vote_kick.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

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
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"

namespace larecomp::vote_kick {
namespace {

constexpr int64_t kKeptOutEveryMs = 15000;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// What the receive thread leaves for the UI thread.
struct Incoming {
    std::mutex mutex;
    std::deque<vote::NoticeTell> notices;
};
Incoming& In() {
    static Incoming* in = new Incoming();  // the receive thread may outlive the statics
    return *in;
}

std::atomic<uint32_t> g_leave{0};  // the game's own number for why it leaves, 0 = stay

std::string Wait(uint32_t seconds) {
    if (seconds < 90) return std::to_string(seconds) + " s";
    const uint32_t minutes = (seconds + 59) / 60;
    if (minutes < 120) return std::to_string(minutes) + " min";
    if (minutes < 48 * 60) return std::to_string((minutes + 59) / 60) + " hours";
    return std::to_string((minutes + 24 * 60 - 1) / (24 * 60)) + " days";
}

// What the relay says, on the UI thread, every frame.
class Votes {
 public:
    void Tick() {
        Receive(NowMs());
    }

 private:
    void Receive(int64_t t) {
        std::deque<vote::NoticeTell> notices;
        {
            Incoming& in = In();
            std::lock_guard<std::mutex> lock(in.mutex);
            notices.swap(in.notices);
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

    std::map<std::pair<uint32_t, uint8_t>, int64_t> noticed_;
};

Votes& State() {
    static Votes* votes = new Votes();
    return *votes;
}

// Draws nothing: it is what runs on the UI thread every frame.
class NoticePump final : public mcla::ui::PanelDialog {
 protected:
    void OnDraw(ImGuiIO&) override { State().Tick(); }
};

}  // namespace

void StartVoteKick(rex::ui::IUISystem& ui) {
    ui.AddDialog(std::make_unique<NoticePump>());
}

void OnTitleMessage(const uint8_t* body, size_t len) {
    if (!len) return;
    Incoming& in = In();
    std::lock_guard<std::mutex> lock(in.mutex);
    switch (vote::Tell(body[0])) {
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

}  // namespace larecomp::vote_kick

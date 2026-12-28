#include "identity_client.h"
#include "settings/immortal.h"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <thread>

#include "settings/larecomp_settings.h"

#include "larecomp_log.h"
#include "../rate_my_ride/rmr_net.h"
#include "../relay_info.h"
#include "../protocol/identity_protocol.h"
#include "identity_notice.h"
#include "identity_schedule.h"
#include "identity_store.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#endif

namespace larecomp::identity {

std::string TransferFailureDetail(const std::string& action, const std::string& status) {
  if (status == "storage_error") return "The nick server could not save right now. Try again later.";
  return action + " failed: " + (status.empty() ? std::string("no answer") : status);
}

namespace {

using Clock = std::chrono::steady_clock;
using Fields = net::Fields;

// Made once and never destroyed (like everything else here): the detached Worker waits on g_cv for as long as the process
// lives, and destroying a condition variable or mutex that a thread still waits on at exit crashed the Linux test (exit 139).
std::mutex& g_mtx = larecomp::Leak<std::mutex>();
std::condition_variable& g_cv = larecomp::Leak<std::condition_variable>();
Status& g_status = larecomp::Leak<Status>();
std::vector<const char*>& g_notice = larecomp::Leak<std::vector<const char*>>();
bool g_started = false;
bool g_kick = false;
bool g_admission_lost = false;
bool g_admission_confirmed = false;
std::string& g_recover_code = larecomp::Leak<std::string>();
bool g_cancel = false;
int g_site_moves = 0;  // 1: allow them, -1: forbid them
// What the last cycle talked to, for recover/cancel outside a cycle.
std::string& g_master_host = larecomp::Leak<std::string>();
uint16_t g_master_port = 0;
uint8_t g_master_key[32] = {};

void Publish(const Status& s) {
    std::vector<const char*> notice;
    if (s.check != Check::kWorking) notice = NameNoticeLines(s.check, s.master_status, KeyStored());
    std::lock_guard<std::mutex> lk(g_mtx);
    if (s.check != Check::kWorking) g_notice = std::move(notice);
    const uint64_t gen = g_status.generation + 1;
    g_status = s;
    g_status.generation = gen;
}

bool OnlineOn() { return larecomp::cvar::GetFlagByName("mcla_online_enable") == "true"; }

// Where the pass finds and keeps what the master hands out: the game's one identity (identity_store.h).
class GameTicketHooks final : public net::TicketHooks {
public:
    bool Cached(const uint8_t (&master_key)[32], Ticket& out) override { return CachedTicket(master_key, out); }
    void Put(const uint8_t (&master_key)[32], const Ticket& ticket) override { StoreTicket(master_key, ticket); }
    void SetRecoveryCode(const std::string& code) override { SetPendingRecoveryCode(code); }
    void Note(const std::string& line) override { LARECOMP_APP_INFO("[identity] {}", line); }
};

// One pass: challenge, ticket, proof (identity_net.cpp), and a question to the nick server when `look` says it is time.
// Returns how long until the next pass.
std::chrono::seconds Cycle(Status& s, LookTimer& look) {
    std::string host;
    uint16_t port = 0;
    relay_info::ConfiguredServer(host, port);
    const KeyPair keys = Keys();
    net::CycleInput in;
    in.host = host;
    in.port = port;
    in.nick = Nick();
    in.keys = &keys;
    in.claim = KeyStored() ? net::ClaimMode::kAlways : net::ClaimMode::kNever;
    GameTicketHooks hooks;
    net::CycleOutput out;
    std::chrono::seconds next = net::Cycle(s, in, hooks, &out);
    if (out.master_known) {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_master_host = out.master_host;
        g_master_port = out.master_port;
        std::memcpy(g_master_key, out.master_key, 32);
    }
    if (s.check == Check::kTaken || s.check == Check::kClaimPending) s.site = SiteMoves::kUnknown;  // not our nick
    if (s.check != Check::kVerified) return next;
    if (!s.master_status.empty()) {
        look.Asked(Clock::now(), true);  // the pass itself needed a new ticket
    } else if (KeyStored() && look.Due(Clock::now())) {
        // Verified already: a nick server that is slow or down must not keep the player waiting.
        Publish(s);
        const net::Look seen = net::LookAgain(s, in, out, hooks);
        look.Asked(Clock::now(), seen != net::Look::kNoAnswer);
        if (seen == net::Look::kLost) {
            const std::string relay = s.relay;
            s = Status{};
            s.relay = relay;
            next = net::Cycle(s, in, hooks, nullptr);
        }
    }
    return next;
}

void HandleRequests(Status& s) {
    std::string code;
    bool cancel;
    int site_moves;
    std::string mhost;
    uint16_t mport;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        code.swap(g_recover_code);
        cancel = g_cancel;
        g_cancel = false;
        site_moves = g_site_moves;
        g_site_moves = 0;
        mhost = g_master_host;
        mport = g_master_port;
    }
    if (!KeyStored() || mhost.empty()) return;
    if (site_moves) {
        const std::string op = site_moves > 0 ? "site-allow" : "site-forbid";
        const Fields f = net::MasterCall(mhost, mport, op, Nick(), Keys(), "", net::Options{});
        const std::string st = f.count("status") ? f.at("status") : "";
        // Without an answer nothing changes: the next answer of the website asks for it again.
        if (st == "ok") s.site = net::SiteMovesFrom(f);
        LARECOMP_APP_INFO("[identity] {} \"{}\": {}", op, Nick(), st);
    }
    if (!code.empty()) {
        const Fields f = net::MasterCall(mhost, mport, "recover", Nick(), Keys(), code, net::Options{});
        const std::string st = f.count("status") ? f.at("status") : "";
        if (st == "pending") {
            s.check = Check::kClaimPending;
            // .at() would throw on a master that answers "pending" without a time, and this thread has no handler.
            s.claim_until = std::atoll(f.count("until") ? f.at("until").c_str() : "0");
            s.detail = "recovery code accepted";
        } else if (st == "bad_code") {
            s.detail = "that recovery code is wrong";
        } else if (st == "rate_limited") {
            s.detail = "too many tries; wait an hour";
        } else if (st == "already_yours") {
            s.detail = "this nick is already yours";
        } else {
            s.detail = TransferFailureDetail("recovery", st);
        }
        LARECOMP_APP_INFO("[identity] recover \"{}\": {}", Nick(), st);
    }
    if (cancel) {
        const Fields f = net::MasterCall(mhost, mport, "cancel", Nick(), Keys(), "", net::Options{});
        const std::string st = f.count("status") ? f.at("status") : "";
        if (st == "ok") {
            s.incoming_until = 0;
            if (f.count("recovery") && PlausibleRecoveryCode(f.at("recovery"))) SetPendingRecoveryCode(f.at("recovery"));
            s.detail = "transfer cancelled; you have a new recovery code";
        } else {
            s.detail = TransferFailureDetail("cancel", st);
        }
        LARECOMP_APP_INFO("[identity] cancel transfer of \"{}\": {}", Nick(), st);
    }
}

void Worker() {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);  // counted: harmless next to the SDK's own
#endif
    std::string last_server;
    bool last_online = false;
    Schedule schedule;
    LookTimer look;
    std::minstd_rand random(std::random_device{}());
    // Whether the last pass was online with the identity loaded. A recover or
    // cancel request only wakes the loop then: offline it stays queued until
    // the game goes online, instead of waking the loop on every pass.
    bool serving = false;
    Status s;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(g_mtx);
            g_cv.wait_until(lk, (std::min)(schedule.Next(), Clock::now() + std::chrono::seconds(2)),
                            [serving] {
                                return g_kick || g_admission_lost ||
                                       (serving && (!g_recover_code.empty() || g_cancel || g_site_moves));
                            });
        }
        SaveUnsaved();
        const bool online = OnlineOn();
        bool kick;
        bool requests;
        bool transfer;
        bool lost;
        bool confirmed;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            kick = g_kick;
            g_kick = false;
            transfer = !g_recover_code.empty() || g_cancel;
            requests = transfer || g_site_moves;
            lost = g_admission_lost;
            confirmed = g_admission_confirmed;
            g_admission_lost = g_admission_confirmed = false;
        }
        if (!online || !Loaded()) {
            if (last_online || s.check != Check::kOff) {
                s = Status{};
                Publish(s);
            }
            last_online = false;
            serving = false;
            // Offline the next look is 2 s away; a pass left due in the past
            // made the wait return at once and the loop spin a core for as long
            // as the game stayed offline.
            schedule.Reset();
            look.Reset();
            schedule.Passed(Clock::now(), std::chrono::seconds(2), false);
            continue;
        }
        serving = true;
        const std::string server = larecomp::cvar::GetFlagByName("mcla_online_server") + "|" +
                                   larecomp::cvar::GetFlagByName("mcla_online_port");
        if (requests) {
            HandleRequests(s);
            Publish(s);
            if (transfer) kick = true;
        }
        if (online != last_online || server != last_server) schedule.Reset();
        if (kick || server != last_server) look.Reset();
        if (confirmed) schedule.Confirmed();
        if (lost) schedule.Lost(Clock::now(), std::uniform_real_distribution<double>(0.0, 1.0)(random));
        if (!kick && online == last_online && server == last_server && !schedule.Due(Clock::now())) continue;
        Status fresh;
        fresh.incoming_until = s.incoming_until;
        if (server == last_server) fresh.site = s.site;  // another server may have another master
        last_online = online;
        last_server = server;
        fresh.check = Check::kWorking;
        fresh.detail = "checking the nick with the server...";
        fresh.relay = s.relay;
        Publish(fresh);
        if (schedule.Starting(Clock::now()))
            LARECOMP_APP_INFO("[identity] the server no longer knows this name: checking again");
        const std::chrono::seconds wait = Cycle(fresh, look);
        schedule.Passed(Clock::now(), wait, fresh.check == Check::kVerified);
        const bool changed = fresh.check != s.check || fresh.detail != s.detail;
        s = fresh;
        Publish(s);
        if (changed) {
            if (s.master_status.empty() || s.master_status == "ok")
                LARECOMP_APP_INFO("[identity] {} ({})", s.detail, s.relay);
            else
                LARECOMP_APP_INFO("[identity] {} ({}, master status {})", s.detail, s.relay,
                                  s.master_status);
        }
    }
}

}  // namespace

void StartClient() {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_started) return;
    g_started = true;
    std::thread(Worker).detach();
}

std::vector<const char*> CurrentNameNotice() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_notice;
}

Status GetStatus() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_status;
}

bool VerifiedTicket(Ticket& out) {
    uint8_t master_key[32];
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_status.check != Check::kVerified) return false;
        std::memcpy(master_key, g_master_key, sizeof(master_key));
    }
    return CachedTicket(master_key, out);
}

void CheckNow() {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_kick = true;
    g_cv.notify_all();
}

void AdmissionLost() {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_admission_lost = true;
    g_cv.notify_all();
}

void AdmissionConfirmed() {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_admission_confirmed = true;
}

void RequestRecover(const std::string& code) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_recover_code = code;
    g_cv.notify_all();
}

void RequestCancelTransfer() {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_cancel = true;
    g_cv.notify_all();
}

void RequestSiteMoves(bool allow) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_site_moves = allow ? 1 : -1;
    g_cv.notify_all();
}

}  // namespace larecomp::identity

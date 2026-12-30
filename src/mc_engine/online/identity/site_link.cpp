#include "site_link.h"

#include <chrono>
#include <exception>
#include <mutex>
#include <thread>

#include "identity_client.h"
#include "identity_store.h"
#include "larecomp_log.h"
#include "settings/immortal.h"
#include "site_link_core.h"
#include "site_post.h"

namespace larecomp::identity {
namespace {

using Clock = std::chrono::steady_clock;

constexpr char kPath[] = "/api/game/v1/code";
constexpr size_t kMostAnswer = 4096;

struct State {
    std::mutex mtx;
    bool working = false;
    std::string code;
    Clock::time_point until;
    std::string problem;
};
State& g_state = larecomp::Leak<State>();

SiteLinkAnswer Ask() {
    SiteLinkAnswer out;
    SiteAddress site;
    if (!ConfiguredSite(site)) {
        out.problem = "The website address (online_site) is not valid.";
        return out;
    }
    Ticket ticket;
    if (!KeyStored() || RestartNeeded() || !VerifiedTicket(ticket)) {
        out.problem = "Your name is not verified yet. Go online, wait for Verified, then try again.";
        return out;
    }
    const SiteReply reply = PostSiteRequest(site, Keys(), ticket, NowUnix(),
                                        [&site](const std::string& body) { return PostToSite(site, kPath, body, kMostAnswer); });
    out = ReadSiteLinkAnswer(reply.status, reply.body);
    // The code itself stays out of the log: players send their logs to each other.
    if (out.code.empty())
        LARECOMP_APP_WARN("[identity] no code from {}: HTTP {} {}", site.authority, reply.status, reply.why);
    else
        LARECOMP_APP_INFO("[identity] got a code from {}", site.authority);
    return out;
}

void Work() {
    SiteLinkAnswer answer;
    try {
        answer = Ask();
    } catch (const std::exception&) {
        answer = SiteLinkAnswer{};
        answer.problem = "The code could not be asked for. Try again.";
    }
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.working = false;
    g_state.code = answer.code;
    g_state.until = Clock::now() + std::chrono::seconds(answer.seconds);
    g_state.problem = answer.problem;
}

}  // namespace

SiteLink GetSiteLink() {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    SiteLink out;
    out.working = g_state.working;
    out.problem = g_state.problem;
    if (!g_state.code.empty()) {
        const auto left = std::chrono::ceil<std::chrono::seconds>(g_state.until - Clock::now()).count();
        if (left > 0) {
            out.code = g_state.code;
            out.seconds_left = int(left);
        } else {
            g_state.code.clear();
            g_state.problem = out.problem = "That code ran out. Get a new one.";
        }
    }
    return out;
}

void RequestSiteCode() {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    if (g_state.working) return;
    g_state.code.clear();
    g_state.problem.clear();
    try {
        std::thread(Work).detach();
        g_state.working = true;
    } catch (const std::exception&) {
        g_state.problem = "The code could not be asked for. Try again.";
    }
}

std::string SiteName() {
    SiteAddress site;
    return ConfiguredSite(site) ? site.authority : std::string();
}

std::string SiteCodePage() {
    SiteAddress site;
    return ConfiguredSite(site) ? site.origin + "/account/names" : std::string();
}

}  // namespace larecomp::identity

// The crew list of the website (online_site), for the tags beside the players' names.
//
// The whole list is asked for, never a name: the website does not learn who plays with
// whom, and a player cannot claim a crew by saying so. The names in an online room are
// the ones the master vouched for.

#include "crew_client.h"

#include <chrono>
#include <exception>
#include <mutex>
#include <thread>

#include "larecomp_log.h"
#include "mc_engine/online/identity/site_post.h"
#include "mc_engine/online/system_link.h"
#include "settings/immortal.h"

namespace larecomp::crew {
namespace {

#include "crew_symbols.inc"

using Clock = std::chrono::steady_clock;
using std::chrono::minutes;
using std::chrono::seconds;

constexpr char kPath[] = "/api/game/v1/crews";
constexpr size_t kMostAnswer = 8 * 1024 * 1024;
constexpr auto kEvery = minutes(5);
constexpr auto kNewRoom = seconds(60);     // entering a room asks again when the list is older than this
constexpr auto kAfterFailure = minutes(2);
constexpr auto kNoCrews = minutes(30);     // the website has no crews (HTTP 404)
constexpr auto kSessionGone = seconds(10); // the session flag drops for a moment between screens

struct State {
    std::mutex mtx;
    bool working = false;
    bool in_room = false;
    Clock::time_point asked{}, due{}, seen{};
    std::string site;  // the one `list` is from
    std::shared_ptr<const List> list = std::make_shared<const List>();
    const std::shared_ptr<const List> none = std::make_shared<const List>();
};
State& g_state = larecomp::Leak<State>();

void Ask(const identity::SiteAddress& site, const std::string& version) {
    const identity::SiteReply reply =
        identity::PostToSite(site, kPath, version.empty() ? std::string() : "have=" + version + "\n", kMostAnswer);
    auto list = std::make_shared<List>();
    const Answer answer = reply.status == 200 ? ReadList(reply.body, *list) : Answer::kBad;
    if (answer == Answer::kNew)
        LARECOMP_APP_INFO("[crews] {} crews, {} players from {}", list->crews.size(), list->players.size(), site.authority);
    else if (answer == Answer::kBad)
        LARECOMP_APP_WARN("[crews] no list from {}: HTTP {} {}", site.authority, reply.status, reply.why);
    std::lock_guard<std::mutex> lk(g_state.mtx);
    if (answer == Answer::kNew) g_state.list = std::move(list);
    if (reply.status == 404) g_state.list = g_state.none;
    if (answer == Answer::kBad) g_state.due = Clock::now() + (reply.status == 404 ? kNoCrews : kAfterFailure);
}

void Work(const identity::SiteAddress& site, const std::string& version) {
    try {
        Ask(site, version);
    } catch (const std::exception&) {  // out of memory: the next round tries again
    }
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.working = false;
}

}  // namespace

const Symbol* FindSymbol(std::string_view name) {
    for (const Symbol& s : kSymbols)
        if (name == s.name) return &s;
    return nullptr;
}

void ClientTick() {
    const auto now = Clock::now();
    const bool room = SystemLinkOnlineConnected() && SystemLinkSessionUp();
    std::lock_guard<std::mutex> lk(g_state.mtx);
    if (!room) {
        if (g_state.in_room && now - g_state.seen > kSessionGone) g_state.in_room = false;
        return;
    }
    g_state.seen = now;
    if (!g_state.in_room) {
        g_state.in_room = true;
        if (now - g_state.asked > kNewRoom && g_state.due <= g_state.asked + kEvery) g_state.due = now;
    }
    if (g_state.working || now < g_state.due) return;
    g_state.asked = now;
    g_state.due = now + kEvery;
    identity::SiteAddress site;
    if (!identity::ConfiguredSite(site)) {
        g_state.list = g_state.none;
        return;
    }
    if (g_state.site != site.origin) {
        g_state.site = site.origin;
        g_state.list = g_state.none;
    }
    try {
        std::thread(Work, site, g_state.list->version).detach();
        g_state.working = true;
    } catch (const std::exception&) {
    }
}

std::shared_ptr<const List> Current() {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    return g_state.in_room ? g_state.list : g_state.none;
}

}  // namespace larecomp::crew

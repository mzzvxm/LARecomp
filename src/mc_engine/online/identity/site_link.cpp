#include "site_link.h"

#include <chrono>
#include <exception>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#endif

#include "settings/larecomp_settings.h"

#include "identity_client.h"
#include "identity_store.h"
#include "larecomp_log.h"
#include "os/curl_get.h"
#include "settings/immortal.h"
#include "site_link_core.h"

namespace larecomp::identity {
namespace {

using Clock = std::chrono::steady_clock;

constexpr char kPath[] = "/api/game/v1/code";
constexpr size_t kMostAnswer = 4096;
constexpr auto kTimeLimit = std::chrono::seconds(20);

struct State {
    std::mutex mtx;
    SiteCode kind = SiteCode::kLink;
    SiteLinked linked = SiteLinked::kUnknown;
    bool asking_linked = false;
    Clock::time_point linked_at;  // the last question; zero = none yet
    bool working = false;
    std::string code;
    Clock::time_point until;
    std::string problem;
};
State& g_state = larecomp::Leak<State>();

bool CodeLive() { return !g_state.code.empty() && Clock::now() < g_state.until; }  // g_state.mtx held

struct Reply {
    long status = 0;  // 0: no answer
    std::string body;
    std::string why;  // for the log
};

#ifdef _WIN32

struct Handle {
    HINTERNET h = nullptr;
    explicit Handle(HINTERNET handle) : h(handle) {}
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

Reply Post(const SiteAddress& site, const std::string& body) {
    Reply out;
    const auto failed = [&](const char* step) {
        out.status = 0;
        out.body.clear();
        out.why = std::string(step) + ", error " + std::to_string(GetLastError());
        return out;
    };
    // A site on this PC is not looked for behind a proxy.
    const Handle session(WinHttpOpen(L"larecomp/1.0",
                                     site.secure ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h) return failed("open");
    WinHttpSetTimeouts(session.h, 5000, 5000, 10000, 10000);
    const std::wstring host(site.host.begin(), site.host.end());  // ASCII (ParseSite)
    const Handle connection(WinHttpConnect(session.h, host.c_str(), site.port, 0));
    if (!connection.h) return failed("connect");
    const std::wstring path(kPath, kPath + sizeof(kPath) - 1);
    const Handle request(WinHttpOpenRequest(connection.h, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, site.secure ? WINHTTP_FLAG_SECURE : 0));
    if (!request.h) return failed("request");
    // The site named in the signature is the one that answers: no redirects, no cookies, no sign-in.
    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!WinHttpSetOption(request.h, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off))) return failed("options");
    const auto deadline = Clock::now() + kTimeLimit;
    if (!WinHttpSendRequest(request.h, L"Content-Type: text/plain; charset=utf-8", DWORD(-1),
                            const_cast<char*>(body.data()), DWORD(body.size()), DWORD(body.size()), 0) ||
        !WinHttpReceiveResponse(request.h, nullptr))
        return failed("send");
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        return failed("status");
    char buffer[1024];
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(request.h, buffer, sizeof(buffer), &read)) return failed("read");
        if (!read) break;
        out.body.append(buffer, read);
        if (out.body.size() > kMostAnswer || Clock::now() > deadline) {
            out.body.clear();
            out.why = "the answer is too long or too slow";
            return out;
        }
    }
    out.status = long(status);
    return out;
}

#else

Reply Post(const SiteAddress& site, const std::string& body) {
    const os::HttpGetResult r = os::HttpPostText(site.origin + kPath, body, kTimeLimit, kMostAnswer);
    return Reply{r.ok ? r.status : 0, r.body, r.why};
}

#endif

bool Site(SiteAddress& out) { return ParseSite(larecomp::cvar::GetFlagByName("online_site"), out); }

SiteLinkAnswer Ask(SiteCode kind) {
    SiteLinkAnswer out;
    SiteAddress site;
    if (!Site(site)) {
        out.problem = "The website address (online_site) is not valid.";
        return out;
    }
    SiteQuestion question;
    if (kind == SiteCode::kRecover) {
        if (!KeyStored() || RestartNeeded()) {
            out.problem = "Restart the game, then try again.";
            return out;
        }
        question = AskToRecover(Nick());
    } else {
        Ticket ticket;
        if (!KeyStored() || RestartNeeded() || !VerifiedTicket(ticket)) {
            out.problem = "Your name is not verified yet. Go online, wait for Verified, then try again.";
            return out;
        }
        question = AskWithTicket("link", ticket);
    }
    const Reply reply = PostSiteRequest(site, Keys(), question, NowUnix(),
                                        [&site](const std::string& body) { return Post(site, body); });
    out = ReadSiteLinkAnswer(reply.status, reply.body);
    // The code itself stays out of the log: players send their logs to each other.
    if (out.code.empty())
        LARECOMP_APP_WARN("[identity] no code from {}: HTTP {} {}", site.authority, reply.status, reply.why);
    else
        LARECOMP_APP_INFO("[identity] got a code from {}", site.authority);
    return out;
}

void WorkLinked(const SiteAddress& site, const Ticket& ticket) {
    SiteLinked linked = SiteLinked::kUnknown;
    try {
        const Reply reply = PostSiteRequest(site, Keys(), AskWithTicket("status", ticket), NowUnix(),
                                            [&site](const std::string& body) { return Post(site, body); });
        linked = ReadSiteLinked(reply.status, reply.body);
    } catch (const std::exception&) {
    }
    bool code_live;
    {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        // Another code was asked for meanwhile: this answer is from before it.
        code_live = g_state.working || CodeLive();
    }
    const bool asked = SiteAsked();
    const SiteStep step = AfterSiteAnswer(asked, code_live, GetStatus().site, linked);
    if (step.asked != asked) SetSiteAsked(step.asked);
    if (step.moves) RequestSiteMoves(step.moves > 0);
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.asking_linked = false;
    if (linked != SiteLinked::kUnknown) g_state.linked = linked;
}

void Work(SiteCode kind) {
    SiteLinkAnswer answer;
    try {
        answer = Ask(kind);
    } catch (const std::exception&) {
        answer = SiteLinkAnswer{};
        answer.problem = "The code could not be asked for. Try again.";
    }
    if (!answer.code.empty()) SetSiteAsked(true);
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.working = false;
    g_state.code = answer.code;
    g_state.until = Clock::now() + std::chrono::seconds(answer.seconds);
    g_state.problem = answer.problem;
    g_state.linked_at = {};  // ask about the link soon
}

}  // namespace

SiteLink GetSiteLink() {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    SiteLink out;
    out.kind = g_state.kind;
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

void RequestSiteCode(SiteCode kind) {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    if (g_state.working) return;
    g_state.kind = kind;
    g_state.code.clear();
    g_state.problem.clear();
    try {
        std::thread(Work, kind).detach();
        g_state.working = true;
    } catch (const std::exception&) {
        g_state.problem = "The code could not be asked for. Try again.";
    }
}

SiteLinked GetSiteLinked() {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    return g_state.linked;
}

void WatchSiteLink() {
    const Status status = GetStatus();
    if (status.check != Check::kVerified) return;
    const bool asked = SiteAsked();
    std::chrono::seconds gap;
    {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        gap = SiteAskGap(asked, CodeLive(), status.site);
        if (gap.count() == 0 || g_state.asking_linked || g_state.working) return;
        if (g_state.linked_at != Clock::time_point{} && Clock::now() - g_state.linked_at < gap) return;
    }
    SiteAddress site;
    Ticket ticket;
    const bool ready = Site(site) && KeyStored() && !RestartNeeded() && VerifiedTicket(ticket);
    std::lock_guard<std::mutex> lk(g_state.mtx);
    if (g_state.asking_linked) return;
    // This is called every frame and the ticket is a file: when there is none, look again in ten seconds.
    g_state.linked_at = ready ? Clock::now() : Clock::now() - gap + std::chrono::seconds(10);
    if (!ready) return;
    try {
        std::thread(WorkLinked, site, ticket).detach();
        g_state.asking_linked = true;
    } catch (const std::exception&) {
    }
}

std::string SiteName() {
    SiteAddress site;
    return Site(site) ? site.authority : std::string();
}

std::string SiteCodePage() {
    SiteAddress site;
    return Site(site) ? site.origin + "/account/names" : std::string();
}

}  // namespace larecomp::identity

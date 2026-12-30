#include "site_post.h"

#include <chrono>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#endif

#include "os/curl_get.h"
#include "settings/larecomp_settings.h"

namespace larecomp::identity {

using Clock = std::chrono::steady_clock;

constexpr auto kTimeLimit = std::chrono::seconds(20);

#ifdef _WIN32
namespace {

struct Handle {
    HINTERNET h = nullptr;
    explicit Handle(HINTERNET handle) : h(handle) {}
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

}  // namespace

SiteReply PostToSite(const SiteAddress& site, const std::string& path, const std::string& body, size_t most_answer) {
    SiteReply out;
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
    const std::wstring wide_path(path.begin(), path.end());
    const Handle request(WinHttpOpenRequest(connection.h, L"POST", wide_path.c_str(), nullptr, WINHTTP_NO_REFERER,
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
        if (out.body.size() > most_answer || Clock::now() > deadline) {
            out.body.clear();
            out.why = "the answer is too long or too slow";
            return out;
        }
    }
    out.status = long(status);
    return out;
}

#else

SiteReply PostToSite(const SiteAddress& site, const std::string& path, const std::string& body, size_t most_answer) {
    const os::HttpGetResult r = os::HttpPostText(site.origin + path, body, kTimeLimit, most_answer);
    return SiteReply{r.ok ? r.status : 0, r.body, r.why};
}

#endif

bool ConfiguredSite(SiteAddress& out) { return ParseSite(larecomp::cvar::GetFlagByName("online_site"), out); }

}  // namespace larecomp::identity

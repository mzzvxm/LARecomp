#include "xb_live.h"

#include <string_view>

#if defined(LARECOMP_HAS_GUIDE)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace larecomp::xb {

#if defined(LARECOMP_HAS_GUIDE)
namespace {
struct InternetHandle {
    HINTERNET value;
    ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
};

rmr::net::PostResult Failure() {
    const DWORD code = GetLastError();
    return {.timed_out = code == ERROR_WINHTTP_TIMEOUT, .error = "WinHTTP error " + std::to_string(code)};
}
}  // namespace

bool Available() { return true; }

rmr::net::PostResult Send(std::string_view path, std::string_view body, std::string_view token, std::string_view key) {
    InternetHandle session{WinHttpOpen(L"LARecomp", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0)};
    if (!session.value || !WinHttpSetTimeouts(session.value, 3000, rmr::net::kConnectTimeoutMs,
                                               rmr::net::kIoTimeoutMs, rmr::net::kIoTimeoutMs)) return Failure();
    InternetHandle host{WinHttpConnect(session.value, L"360.xb.live", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!host.value) return Failure();
    const std::wstring url(path.begin(), path.end());
    InternetHandle request{WinHttpOpenRequest(host.value, L"POST", url.c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE)};
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!request.value || !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)))
        return Failure();

    std::wstring headers = path.starts_with("/api/mcla/") ? L"Content-Type: application/octet-stream\r\n"
                                                           : L"Content-Type: application/json\r\n";
    if (!token.empty()) headers += L"Authorization: Bearer " + std::wstring(token.begin(), token.end()) + L"\r\n";
    if (!key.empty()) headers += L"Idempotency-Key: " + std::wstring(key.begin(), key.end()) + L"\r\n";
    const auto size = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(request.value, headers.c_str(), DWORD(headers.size()), const_cast<char*>(body.data()), size, size, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr)) return Failure();

    DWORD status = 0, len = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr, &status, &len, nullptr)) return Failure();
    rmr::net::PostResult result;
    result.status = static_cast<int>(status);
    uint8_t buffer[16384];
    for (;;) {
        DWORD count = 0;
        if (!WinHttpReadData(request.value, buffer, sizeof(buffer), &count)) return Failure();
        if (!count) break;
        if (result.body.size() + count > rmr::net::kMaxReplyBytes) return {.error = "xb.live reply is too large"};
        result.body.insert(result.body.end(), buffer, buffer + count);
    }
    result.transport_ok = true;
    return result;
}
#else
bool Available() { return false; }
rmr::net::PostResult Send(std::string_view, std::string_view, std::string_view, std::string_view) {
    return {.error = "xb.live support is off"};
}
#endif

}  // namespace larecomp::xb

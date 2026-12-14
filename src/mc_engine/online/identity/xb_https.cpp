#include "xb_https.h"
#include "xb_live.h"

#include <chrono>
#include <memory>

#include "../rate_my_ride/rmr_protocol.h"

#if defined(LARECOMP_HAS_XB_LIVE)
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <condition_variable>
#include <mutex>
#else
#include <curl/curl.h>
#endif
#endif

namespace larecomp::xb {

using rmr::net::PostResult;

#if defined(LARECOMP_HAS_XB_LIVE)
namespace {

constexpr int kDeadlineMs = rmr::net::kConnectTimeoutMs + rmr::net::kIoTimeoutMs;
constexpr std::string_view kHost = "360.xb.live";

bool AllowedPath(std::string_view path) {
    return path == "/api/link/device/start" || path == "/api/link/device/poll" || path == "/api/account/logout" ||
           path == "/api/mcla/lb/v1" || path == "/api/mcla/lb/v1/write" || path == "/api/mcla/rmr/v1";
}

bool AllowedSession(std::string_view method, std::string_view path) {
    if (method == "POST" && (path == "/api/sync" || path == "/api/sessions")) return true;
    if (method == "GET" && path == "/api/sessions?title_id=545407F8") return true;
    constexpr std::string_view prefix = "/api/sessions/";
    if (!path.starts_with(prefix)) return false;
    path.remove_prefix(prefix.size());
    if (method == "POST" && path.ends_with("/qos")) path.remove_suffix(4);
    else if (method != "GET" && method != "DELETE") return false;
    return path.size() == 16 && path.find_first_not_of("0123456789abcdefABCDEF") == std::string_view::npos;
}

struct Request {
    std::string_view path, body, token, key;
    const char* method = "POST";
    const char* ContentType() const {
        return path.starts_with("/api/mcla/") ? "Content-Type: application/octet-stream" : "Content-Type: application/json";
    }
};

#ifdef _WIN32
struct InternetHandle {
    HINTERNET value;
    ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
};

PostResult Failure(DWORD code = GetLastError()) {
    return {.timed_out = code == ERROR_WINHTTP_TIMEOUT, .error = "WinHTTP error " + std::to_string(code)};
}

// WinHTTP's receive timeout restarts per packet. Wait on async completions against one
// absolute deadline, then close the request to cancel any outstanding operation.
// WinHTTP can still touch both buffers after cancellation, until HANDLE_CLOSING.
struct Transfer {
    std::string upload;
    uint8_t buffer[16384];
    std::mutex mutex;
    std::condition_variable ready;
    bool complete = false;
    DWORD error = 0, count = 0;

    static void CALLBACK Notify(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD length) {
        auto* self = reinterpret_cast<Transfer*>(context);
        if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
            delete self;
            return;
        }
        if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CREATED) return;
        std::lock_guard lock(self->mutex);
        if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR)
            self->error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError;
        if (status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE) self->count = length;
        self->complete = true;
        self->ready.notify_one();
    }

    DWORD Wait(std::chrono::steady_clock::time_point deadline) {
        std::unique_lock lock(mutex);
        if (!ready.wait_until(lock, deadline, [this] { return complete; }) ||
            std::chrono::steady_clock::now() >= deadline) return ERROR_WINHTTP_TIMEOUT;
        complete = false;
        return error;
    }
};

PostResult Exchange(const Request& req, std::string_view host, uint16_t port, bool secure, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    InternetHandle session{WinHttpOpen(L"LARecomp", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, WINHTTP_FLAG_ASYNC)};
    if (!session.value || !WinHttpSetTimeouts(session.value, 3000, rmr::net::kConnectTimeoutMs,
                                              rmr::net::kIoTimeoutMs, rmr::net::kIoTimeoutMs)) return Failure();
    const std::wstring name(host.begin(), host.end());
    InternetHandle connection{WinHttpConnect(session.value, name.c_str(), port, 0)};
    if (!connection.value) return Failure();
    const std::wstring url(req.path.begin(), req.path.end());
    const std::string_view verb(req.method);
    const std::wstring method(verb.begin(), verb.end());
    InternetHandle request{WinHttpOpenRequest(connection.value, method.c_str(), url.c_str(), nullptr, nullptr, nullptr,
                                               secure ? WINHTTP_FLAG_SECURE : 0)};
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!request.value || !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)))
        return Failure();

    auto state = std::make_unique<Transfer>();
    state->upload = req.body;
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(state.get());
    constexpr DWORD flags = WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
                            WINHTTP_CALLBACK_FLAG_READ_COMPLETE | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR |
                            WINHTTP_CALLBACK_FLAG_HANDLES;
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
        WinHttpSetStatusCallback(request.value, Transfer::Notify, flags, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
        return Failure();
    auto* transfer = state.release();  // owned by the request's final callback

    std::string fields = std::string(req.ContentType()) + "\r\n";
    if (!req.token.empty()) fields += "Authorization: Bearer " + std::string(req.token) + "\r\n";
    if (!req.key.empty()) fields += "Idempotency-Key: " + std::string(req.key) + "\r\n";
    const std::wstring headers(fields.begin(), fields.end());
    const auto size = static_cast<DWORD>(transfer->upload.size());
    if (!WinHttpSendRequest(request.value, headers.c_str(), DWORD(headers.size()), transfer->upload.data(),
                            size, size, context)) return Failure();
    if (DWORD error = transfer->Wait(deadline)) return Failure(error);
    if (!WinHttpReceiveResponse(request.value, nullptr)) return Failure();
    if (DWORD error = transfer->Wait(deadline)) return Failure(error);
    DWORD status = 0, len = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr, &status, &len, nullptr)) return Failure();
    PostResult result;
    result.status = static_cast<int>(status);
    for (;;) {
        if (!WinHttpReadData(request.value, transfer->buffer, sizeof(transfer->buffer), nullptr)) return Failure();
        if (DWORD error = transfer->Wait(deadline)) return Failure(error);
        if (!transfer->count) break;
        if (transfer->count > rmr::net::kMaxReplyBytes - result.body.size()) return {.error = "xb.live reply is too large"};
        result.body.insert(result.body.end(), transfer->buffer, transfer->buffer + transfer->count);
    }
    result.transport_ok = true;
    return result;
}

#else
struct Headers {
    curl_slist* list = nullptr;
    ~Headers() { curl_slist_free_all(list); }

    bool Add(const std::string& field) {
        auto* next = curl_slist_append(list, field.c_str());
        if (!next) return false;
        list = next;
        return true;
    }
};

size_t Collect(char* data, size_t size, size_t count, void* user) {
    auto& result = *static_cast<PostResult*>(user);
    if (size && count > (rmr::net::kMaxReplyBytes - result.body.size()) / size) {
        result.error = "xb.live reply is too large";
        return 0;
    }
    result.body.insert(result.body.end(), data, data + size * count);
    return size * count;
}

PostResult Exchange(const Request& req, std::string_view host, uint16_t port, bool secure, int timeout_ms) {
    static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (init != CURLE_OK) return {.error = "Cannot initialize libcurl"};
    Headers headers;
    if (!headers.Add(req.ContentType()) ||
        (!req.token.empty() && !headers.Add("Authorization: Bearer " + std::string(req.token))) ||
        (!req.key.empty() && !headers.Add("Idempotency-Key: " + std::string(req.key))))
        return {.error = "Cannot allocate xb.live request headers"};

    const auto url = (secure ? "https://" : "http://") + std::string(host) + ":" + std::to_string(port) + std::string(req.path);
    PostResult result;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> easy(curl_easy_init(), curl_easy_cleanup);
    auto* curl = easy.get();
    if (!curl || curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) ||
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) || curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L) ||
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) || curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) ||
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_ms)) ||
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(rmr::net::kConnectTimeoutMs)) ||
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.list) ||
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, req.method) ||
        (std::string_view(req.method) == "POST" &&
         (curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(req.body.size())) ||
          curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.body.empty() ? "" : req.body.data()))) ||
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, Collect) || curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result))
        return {.error = "Cannot configure xb.live HTTPS"};
    const auto code = curl_easy_perform(curl);
    if (code != CURLE_OK)
        return {.timed_out = code == CURLE_OPERATION_TIMEDOUT,
                .error = result.error.empty() ? curl_easy_strerror(code) : result.error};
    long status = 0;
    if (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK || !status)
        return {.error = "Missing xb.live HTTP status"};
    result.status = static_cast<int>(status);
    result.transport_ok = true;
    return result;
}
#endif
}  // namespace

#ifdef LARECOMP_XB_HTTPS_TEST
PostResult LoopbackSession(uint16_t port, const char* method, std::string_view path) {
    if (!AllowedSession(method, path)) return {.error = "Rejected session route"};
    return Exchange({path, {}, "test-token", {}, method}, "127.0.0.1", port, false, 750);
}
PostResult Loopback(uint16_t port, std::string_view path, bool secure) {
    return Exchange({path, std::string_view("a\0b", 3), "test-token", "test-key"}, "127.0.0.1", port, secure, 750);
}
#endif

bool Available() { return true; }

PostResult SendSession(std::string_view method, std::string_view path, std::string_view body, std::string_view token) {
    if (!AllowedSession(method, path) || token.empty() || body.size() > rmr::kMaxRequestBytes ||
        (method != "POST" && !body.empty())) return {.error = "Invalid live360 request"};
    const std::string verb(method);
    return Exchange({path, body, token, {}, verb.c_str()}, kHost, 443, true, 5000);
}

PostResult Send(std::string_view path, std::string_view body, std::string_view token, std::string_view key) {
    if (!AllowedPath(path) || body.size() > rmr::kMaxRequestBytes) return {.error = "Invalid xb.live request"};
    return Exchange({path, body, token, key}, kHost, 443, true, kDeadlineMs);
}
#else
bool Available() { return false; }
bool PumpMultiplayer() { return false; }
PostResult SendSession(std::string_view, std::string_view, std::string_view, std::string_view) {
    return {.error = "xb.live support is off"};
}
PostResult Send(std::string_view, std::string_view, std::string_view, std::string_view) {
    return {.error = "xb.live support is off"};
}
#endif

}  // namespace larecomp::xb

#ifndef REXGLUE_HAS_XEO3_TARGET
//
// Real-world weather, mapped onto MCLA's four skies.
//
// Two free, key-less services, one hour apart:
//   1. https://ipapi.co/json/                  IP -> latitude, longitude, city
//   2. https://api.open-meteo.com/v1/forecast  lat/lon -> WMO weather code
//
// The WMO code is folded onto the engine's weather indices (0 Nice, 1 Cloudy,
// 2 Stormy, 3 Foggy — name table at 0x827E1B00). MCLA has no snow sky, so snow
// codes land on Stormy, which is the closest the game can render.
//
// Everything happens on one background thread that sleeps between polls, so the
// render thread never blocks on the network. The thread is created the first
// time REAL is enabled and idles when it is switched off. An admitted poll
// can finish, and leaving REAL discards its result.
//
// Note the obvious: resolving the location by IP means the request itself
// carries the machine's public IP to those two services. That is the whole
// mechanism, not a side effect.
//

#include "real_weather.h"
#include "real_weather_wake.h"
#include "settings/immortal.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "larecomp_log.h"
#include "os/curl_get.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace {

std::atomic<int> g_index{-1};

std::mutex g_loc_mutex;
std::string& g_location = larecomp::Leak<std::string>();

#if defined(_WIN32)

// Minimal HTTPS GET. Returns the body, or an empty string on any failure.
std::string HttpsGet(const wchar_t* host, const wchar_t* path) {
    std::string body;

    HINTERNET session = WinHttpOpen(L"larecomp/1.0",
                                    WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return body;
    // Never let a stalled socket hold the thread for long.
    WinHttpSetTimeouts(session, 5000, 5000, 10000, 10000);

    HINTERNET connect = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connect) {
        WinHttpCloseHandle(session);
        return body;
    }

    HINTERNET request = WinHttpOpenRequest(connect, L"GET", path, nullptr,
                                           WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           WINHTTP_FLAG_SECURE);
    if (!request) {
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return body;
    }

    if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(request, &avail) || avail == 0) break;
            std::string chunk(avail, '\0');
            DWORD read = 0;
            if (!WinHttpReadData(request, &chunk[0], avail, &read) || read == 0) break;
            chunk.resize(read);
            body += chunk;
            if (body.size() > 256 * 1024) break;  // these responses are tiny
        }
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return body;
}

#else  // !_WIN32

// Linux: the system's libcurl, loaded when it is first needed (os/curl_get.h). Before this the setting WEATHER: REAL did nothing here. The host and path are ASCII
// (the two services' own); anything else is refused. One log line per different failure, not one every five minutes.
// CHECK: libcurl itself is exercised by os/curl_get_test (a local server); the two real services were not asked from Linux, and libcurl.so.4 on SteamOS is assumed (Steam needs it).
std::string HttpsGet(const wchar_t* host, const wchar_t* path) {
    std::string url = "https://";
    for (const wchar_t* part : {host, path}) {
        for (const wchar_t* c = part; *c; ++c) {
            if (*c < 0x20 || *c > 0x7E) return {};
            url.push_back(static_cast<char>(*c));
        }
    }
    const larecomp::os::HttpGetResult got = larecomp::os::HttpGet(url, std::chrono::seconds(15));
    if (!got.ok) {
        static std::mutex mutex;
        static std::string last;
        std::lock_guard<std::mutex> lock(mutex);
        if (got.why != last) {
            last = got.why;
            LARECOMP_APP_INFO("[RealWeather] the request to {} failed: {}", url.substr(0, url.find('/', 8)), got.why);
        }
        return {};
    }
    return got.body;
}

#endif

// Pulls "key": <number> out of a JSON body. Good enough for two flat responses
// with no nesting ambiguity, and avoids dragging in a JSON dependency.
bool JsonNumber(const std::string& body, const char* key, double* out) {
    std::string needle = std::string("\"") + key + "\"";
    size_t at = body.find(needle);
    if (at == std::string::npos) return false;
    at = body.find(':', at + needle.size());
    if (at == std::string::npos) return false;
    ++at;
    while (at < body.size() && (body[at] == ' ' || body[at] == '"')) ++at;
    char* end = nullptr;
    double v = std::strtod(body.c_str() + at, &end);
    if (end == body.c_str() + at) return false;
    *out = v;
    return true;
}

// Same, but only inside the object that follows `"<section>":`. Open-Meteo
// answers with both "current_units" and "current", and both carry a
// "weather_code" — the units one as the string "wmo code". Parsing the first
// match found anywhere picks that string and fails.
bool JsonNumberIn(const std::string& body, const char* section, const char* key,
                  double* out) {
    std::string needle = std::string("\"") + section + "\":";
    size_t at = body.find(needle);
    if (at == std::string::npos) return false;
    return JsonNumber(body.substr(at), key, out);
}

// Locale-independent fixed-point formatting. Never use printf's %f here: with a
// locale that writes decimal commas (pt-BR among them) the URL comes out as
// "latitude=-23,5500" and the service rejects it.
std::wstring FormatCoord(double v) {
    bool neg = v < 0.0;
    if (neg) v = -v;
    long long scaled = static_cast<long long>(v * 10000.0 + 0.5);
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%ls%lld.%04lld", neg ? L"-" : L"", scaled / 10000,
                  scaled % 10000);
    return buf;
}

bool JsonString(const std::string& body, const char* key, std::string* out) {
    std::string needle = std::string("\"") + key + "\"";
    size_t at = body.find(needle);
    if (at == std::string::npos) return false;
    at = body.find(':', at + needle.size());
    if (at == std::string::npos) return false;
    at = body.find('"', at);
    if (at == std::string::npos) return false;
    size_t end = body.find('"', at + 1);
    if (end == std::string::npos) return false;
    *out = body.substr(at + 1, end - at - 1);
    return true;
}

// WMO weather interpretation codes -> MCLA weather index.
int WmoToWeatherIndex(int code) {
    switch (code) {
        case 0:            // clear sky
        case 1:            // mainly clear
            return 0;      // Nice
        case 45:           // fog
        case 48:           // depositing rime fog
            return 3;      // Foggy
        case 2:            // partly cloudy
        case 3:            // overcast
            return 1;      // Cloudy
        default:
            break;
    }
    // 51-67 drizzle/rain, 71-77 snow, 80-86 showers, 95-99 thunderstorm.
    if (code >= 51 && code <= 99) return 2;  // Stormy
    return 1;                                // anything unexpected: Cloudy
}

struct WeatherResult {
    int index;
    std::string location;
};

std::optional<WeatherResult> FetchOnce() {
    std::string geo = HttpsGet(L"ipapi.co", L"/json/");
    double lat = 0.0, lon = 0.0;
    if (geo.empty() || !JsonNumber(geo, "latitude", &lat) ||
        !JsonNumber(geo, "longitude", &lon)) {
        LARECOMP_APP_INFO("[RealWeather] location lookup failed (body: {})",
                          geo.empty() ? std::string("<empty>") : geo.substr(0, 200));
        return std::nullopt;
    }

    std::string city;
    JsonString(geo, "city", &city);

    std::wstring path = L"/v1/forecast?latitude=" + FormatCoord(lat) +
                        L"&longitude=" + FormatCoord(lon) +
                        L"&current=weather_code";

    std::string wx = HttpsGet(L"api.open-meteo.com", path.c_str());
    double code = 0.0;
    if (wx.empty() || !JsonNumberIn(wx, "current", "weather_code", &code)) {
        LARECOMP_APP_INFO("[RealWeather] forecast fetch failed (body: {})",
                          wx.empty() ? std::string("<empty>") : wx.substr(0, 200));
        return std::nullopt;
    }

    const int idx = WmoToWeatherIndex(static_cast<int>(code));
    if (city.empty()) city = "unknown";
    static const char* kNames[] = {"NICE", "CLOUDY", "STORMY", "FOGGY"};
    LARECOMP_APP_INFO("[RealWeather] {} ({:.2f}, {:.2f}): WMO {} -> {} (forecast received)",
                      city, lat, lon, static_cast<int>(code), kNames[idx]);
    return WeatherResult{idx, std::move(city)};
}

void PublishWeather(WeatherResult& result) {
    std::lock_guard lock(g_loc_mutex);
    g_location = std::move(result.location);
    g_index.store(result.index, std::memory_order_relaxed);
}

// The production poller has process lifetime. A fetch already admitted can finish.
class Poller {
public:
    void SetEnabled(bool enabled) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (enabled && !thread_.joinable()) {
                thread_ = std::thread([this] {
                    std::unique_lock<std::mutex> lock(mutex_);
                    wake_.Run(lock, cv_, FetchOnce, PublishWeather);
                });
            }
            if (!wake_.SetEnabled(enabled)) return;
        }
        cv_.notify_one();
    }

    ~Poller() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            wake_.Stop();
        }
        cv_.notify_one();
        if (thread_.joinable()) thread_.join();
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    larecomp::weather::PollWake wake_;
    std::thread thread_;
};

Poller& GetPoller() {
    static Poller& poller = larecomp::Leak<Poller>();
    return poller;
}

}  // namespace

void RealWeather_SetEnabled(bool enabled) {
    GetPoller().SetEnabled(enabled);
}

int RealWeather_GetIndex() {
    return g_index.load(std::memory_order_relaxed);
}

const char* RealWeather_GetLocation() {
    static thread_local std::string copy;
    std::lock_guard<std::mutex> lock(g_loc_mutex);
    copy = g_location;
    return copy.c_str();
}

#else  // REXGLUE_HAS_XEO3_TARGET

#include "real_weather.h"

void RealWeather_SetEnabled(bool) {}
int RealWeather_GetIndex() { return -1; }
const char* RealWeather_GetLocation() { return ""; }

#endif  // REXGLUE_HAS_XEO3_TARGET

#include "mod_download.h"
#include "mod_download_pool.h"
#include "mod_path_rules.h"
#include "settings/immortal.h"

#include "mc_engine/modloader/modloader.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <thread>

#include <rex/platform/file.h>

#include "larecomp_log.h"
#include "../../online/protocol/browser_protocol.h"
#include "../../online/socket_safety.h"
#include "../../online/http_connections.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
static void CloseSocket(SocketHandle s) { closesocket(s); }
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
static void CloseSocket(SocketHandle s) { close(s); }
#endif

#include "../../online/server_alias_lookup.h"

#include "mod_download_publish_rules.h"

namespace fs = std::filesystem;

namespace larecomp::browser {
namespace {

constexpr uint64_t kMaxTotalBytes = 4ull << 30;
constexpr uint64_t kMaxFileBytes = 2ull << 30;
constexpr size_t kMaxManifestBytes = 8u << 20;
constexpr int kMaxMods = 64;
constexpr uint64_t kMaxImageBytes = 1u << 20;

using download::Utf8;

// A path from UTF-8 text (fs::u8path is deprecated in C++20).
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

fs::path ModelsDir() { return mc::modloader::ModRootDir(rex::platform::GetExecutableFolder()); }

fs::path LocalPath(const fs::path& root, const std::string& rel) {
    fs::path out = root;
    size_t start = 0;
    while (start <= rel.size()) {
        size_t slash = rel.find('/', start);
        if (slash == std::string::npos) slash = rel.size();
        out /= FromUtf8(rel.substr(start, slash - start));
        start = slash + 1;
    }
    return out;
}

std::optional<uint64_t> ReadFileHash(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    Fnv1a64 hash;
    std::vector<char> buffer(1 << 20);
    while (file) {
        file.read(buffer.data(), std::streamsize(buffer.size()));
        hash.Add(buffer.data(), size_t(file.gcount()));
    }
    if (file.bad() || !file.eof()) return std::nullopt;
    return hash.h;
}

// Hash of a local file, remembered by (path, size, mtime): tokyo alone is
// ~275 MB, and the check runs on every join.
bool LocalHash(const fs::path& p, uint64_t size, uint64_t* out) {
    static std::mutex m;
    static std::map<std::string, std::pair<std::pair<uint64_t, int64_t>, uint64_t>>& cache = larecomp::Leak<std::map<std::string, std::pair<std::pair<uint64_t, int64_t>, uint64_t>>>();
    std::error_code ec;
    const auto mtime = fs::last_write_time(p, ec);
    if (ec) return false;
    const int64_t t = int64_t(mtime.time_since_epoch().count());
    const std::string key = Utf8(p);
    {
        std::lock_guard<std::mutex> lk(m);
        auto it = cache.find(key);
        if (it != cache.end() && it->second.first == std::make_pair(size, t)) {
            *out = it->second.second;
            return true;
        }
    }
    const auto hash = ReadFileHash(p);
    if (!hash) return false;
    std::lock_guard<std::mutex> lk(m);
    cache[key] = {{size, t}, *hash};
    *out = *hash;
    return true;
}

bool LocalFileMatches(const fs::path& p, const ModFile& f) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) != f.bytes || ec) return false;
    uint64_t h = 0;
    return LocalHash(p, f.bytes, &h) && h == f.hash;
}

void EnsureWinsock() {
#ifdef _WIN32
    static bool started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    (void)started;
#endif
}

bool Resolve(const std::string& host, uint16_t port, sockaddr_in* address, std::string* error) {
    EnsureWinsock();
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(larecomp::server_alias::ConnectHost(host).c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
        *error = "cannot resolve " + host;
        return false;
    }
    std::memcpy(address, res->ai_addr, sizeof(*address));
    freeaddrinfo(res);
    return true;
}

// The last receive failed because the other end dropped the connection.
bool ConnectionReset() {
#ifdef _WIN32
    const int code = WSAGetLastError();
    return code == WSAECONNRESET || code == WSAECONNABORTED;
#else
    return errno == ECONNRESET;
#endif
}

// Waits until the socket is ready, in short steps so that `abort` is heard.
// False after `timeout` or an abort. A failed socket counts as ready: the call
// that follows says what went wrong.
bool WaitFor(SocketHandle s, short events, std::chrono::milliseconds timeout, const std::function<bool()>& abort) {
    namespace http = larecomp::online::http;
    const auto deadline = http::Clock::now() + timeout;
    while (!(abort && abort())) {
        http::PollFd fd{};
        fd.fd = s;
        fd.events = events;
        const int ready = http::PollFds(&fd, 1, 50);
        if (ready > 0) return true;
        if (ready < 0 && !http::InterruptedError(http::LastSocketError())) return true;
        if (http::Clock::now() >= deadline) break;
    }
    return false;
}

bool Connect(SocketHandle s, const sockaddr_in& address, std::chrono::milliseconds timeout,
             const std::function<bool()>& abort) {
    namespace http = larecomp::online::http;
    if (!http::Nonblocking(s)) return false;
    if (connect(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) return true;
#ifdef _WIN32
    if (WSAGetLastError() != WSAEWOULDBLOCK) return false;
#else
    if (errno != EINPROGRESS && errno != EINTR) return false;
#endif
    int code = 0;
    socklen_t size = sizeof(code);
    return WaitFor(s, POLLOUT, timeout, abort) &&
           getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&code), &size) == 0 && code == 0;
}

// GET http://host:port/path, body handed to `sink` as it arrives (sink returns
// false to stop). Plain HTTP/1.1 with Content-Length, which is what the relay
// sends; anything else is an error. `resolved` spares the look-up of `host`.
// `again` says whether the request can be made again: kBusy when the server had
// no room for another download, kDropped when it closed without an answer, kLost
// when the connection could not be made, was cut or went silent. `abort` ends a
// wait for the network at once.
bool HttpGet(const std::string& host, uint16_t port, const std::string& path,
             const std::function<bool(const char*, size_t)>& sink, uint64_t* length, std::string* error,
             const sockaddr_in* resolved = nullptr, download::FetchTry::Result* again = nullptr,
             std::chrono::milliseconds timeout = download::FetchWait{}.idle_timeout,
             const std::function<bool()>& abort = {}) {
    EnsureWinsock();
    sockaddr_in address{};
    if (resolved)
        address = *resolved;
    else if (!Resolve(host, port, &address, error))
        return false;
    const auto lost = [again](download::FetchTry::Result how) {
        if (again) *again = how;
    };
    SocketHandle s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    larecomp::online::NoSigpipe(s);
    if (s == kNoSocket || !Connect(s, address, timeout, abort)) {
        if (s != kNoSocket) CloseSocket(s);
        *error = "cannot connect to " + host + ":" + std::to_string(port);
        lost(download::FetchTry::Result::kLost);
        return false;
    }
    const std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
    if (!WaitFor(s, POLLOUT, timeout, abort) ||
        send(s, req.data(), int(req.size()), larecomp::online::SendFlags()) != int(req.size())) {
        CloseSocket(s);
        *error = "send failed";
        lost(download::FetchTry::Result::kLost);
        return false;
    }
    std::string head;
    std::vector<char> buf(256 * 1024);
    bool silent = false;
    const auto receive = [&] {
        silent = !WaitFor(s, POLLIN, timeout, abort);
        return silent ? -1 : int(recv(s, buf.data(), int(buf.size()), 0));
    };
    uint64_t want = UINT64_MAX, got = 0;
    bool in_body = false, ok = true, cut = false, closed_unanswered = false;
    for (;;) {
        const int n = receive();
        if (n <= 0) {
            cut = true;
            closed_unanswered = !silent && !in_body && head.empty() && (n == 0 || ConnectionReset());
            break;
        }
        const char* p = buf.data();
        size_t left = size_t(n);
        if (!in_body) {
            head.append(p, left);
            const size_t end = head.find("\r\n\r\n");
            if (end == std::string::npos) {
                if (head.size() > 16384) break;
                continue;
            }
            const int status = std::atoi(head.c_str() + (head.find(' ') == std::string::npos ? 0 : head.find(' ') + 1));
            if (status != 200) {
                *error = "server answered HTTP " + std::to_string(status);
                if (status == 503 && again) {
                    // The relay says which of its two 503 answers this is.
                    while (head.size() < 16384) {
                        const int more = receive();
                        if (more <= 0) break;
                        head.append(buf.data(), size_t(more));
                    }
                    if (head.find("too many downloads") != std::string::npos) *again = download::FetchTry::Result::kBusy;
                }
                ok = false;
                break;
            }
            std::string lower = head.substr(0, end);
            for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
            const size_t cl = lower.find("content-length:");
            if (cl == std::string::npos) {
                *error = "no Content-Length";
                ok = false;
                break;
            }
            want = std::strtoull(lower.c_str() + cl + 15, nullptr, 10);
            if (length) *length = want;
            in_body = true;
            const std::string body = head.substr(end + 4);
            head.clear();
            if (!body.empty()) {
                got += body.size();
                if (!sink(body.data(), body.size())) {
                    ok = false;
                    *error = "cancelled";
                    break;
                }
            }
        } else {
            got += left;
            if (!sink(p, left)) {
                ok = false;
                *error = "cancelled";
                break;
            }
        }
        if (in_body && got >= want) break;
    }
    CloseSocket(s);
    if (ok && (!in_body || got != want)) {
        *error = silent ? "the server stopped answering" : in_body ? "connection closed early" : "no answer";
        if (cut) lost(closed_unanswered ? download::FetchTry::Result::kDropped : download::FetchTry::Result::kLost);
        ok = false;
    }
    return ok;
}

std::string UrlEncodePath(const std::string& p) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : p) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            o += char(c);
        } else {
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 15];
        }
    }
    return o;
}

// A small answer, asked again while the connection fails, for `wait.list_limit`
// in all. `gone` is set when it was the connection that failed to the end.
bool AskFor(const std::string& host, uint16_t port, const std::string& path, size_t max_bytes, std::string& body,
            const std::atomic<bool>* cancel, const download::FetchWait& wait, std::string& error, bool* gone = nullptr) {
    using Result = download::FetchTry::Result;
    using Clock = std::chrono::steady_clock;
    static const std::atomic<bool> never{false};
    const std::atomic<bool>& stop_asked = cancel ? *cancel : never;
    const auto end = Clock::now() + wait.list_limit;
    auto limits = wait;
    limits.busy_limit = limits.lost_limit = wait.list_limit;
    limits.longest_lost_pause = (std::min)(std::chrono::milliseconds(1000), wait.longest_lost_pause);
    std::string last;
    bool lost = false;
    download::DownloadLine line;
    const auto ask = [&](size_t, const std::atomic<bool>&) -> download::FetchTry {
        const auto start = Clock::now();
        if (!last.empty() && start >= end) return {Result::kFailed, last};
        // A try that has brought nothing yet is given up early enough for another.
        const auto first_byte_by = (std::min)(start + wait.list_try, end);
        body.clear();
        Result again = Result::kFailed;
        std::string why;
        const bool ok = HttpGet(
            host, port, path,
            [&](const char* d, size_t n) {
                body.append(d, n);
                return body.size() <= max_bytes;
            },
            nullptr, &why, nullptr, &again, wait.idle_timeout,
            [&] { return stop_asked.load() || (body.empty() && Clock::now() >= first_byte_by); });
        lost = !ok && again != Result::kFailed;
        if (ok) return {};
        last = why;
        return {again, why};
    };
    error = download::FetchFiles(1, 1, stop_asked, line, ask, {}, limits);
    if (gone) *gone = lost && !error.empty();
    return error.empty();
}

}  // namespace

bool ModCheck::RequiredReady() const {
    for (const auto& m : mods)
        if (m.required && m.state != ModState::kInstalled) return false;
    return ok;
}

bool ModCheck::AllReady() const {
    for (const auto& m : mods)
        if (m.state != ModState::kInstalled) return false;
    return ok;
}

ModInfo ParseModInfo(const std::string& text) {
    ModInfo info;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        const size_t eq = line.find('=');
        const size_t start = line.find_first_not_of(" \t\xEF\xBB\xBF");
        if (eq == std::string::npos || start == std::string::npos || line[start] == '#' || start >= eq) continue;
        std::string key = line.substr(start, eq - start);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        std::string value;
        const size_t v = line.find_first_not_of(" \t", eq + 1);
        if (v == std::string::npos) continue;
        if (line[v] == '"') {
            for (size_t i = v + 1; i < line.size() && line[i] != '"'; ++i) {
                if (line[i] == '\\' && i + 1 < line.size()) {
                    const char e = line[++i];
                    value += e == 'n' ? '\n' : e;
                } else {
                    value += line[i];
                }
            }
        } else {
            value = line.substr(v);
            while (!value.empty() && (value.back() == '\r' || value.back() == ' ')) value.pop_back();
        }
        // Text from someone else: no control characters but newlines, capped.
        std::string clean;
        for (char c : value)
            if (static_cast<unsigned char>(c) >= 0x20 || c == '\n') clean += c;
        if (clean.size() > 600) clean.resize(600);
        if (key == "title") info.title = clean.substr(0, 64);
        else if (key == "description") info.description = clean;
        else if (key == "author") info.author = clean.substr(0, 48);
        else if (key == "version") info.version = clean.substr(0, 24);
        else if (key == "image") info.image = clean.substr(0, 120);
    }
    if (!info.image.empty() && !ValidModPath(info.image)) info.image.clear();
    return info;
}

ModInfo ReadLocalModInfo(const fs::path& mod_dir) {
    std::ifstream f(mod_dir / "mod.toml", std::ios::binary);
    if (!f) return {};
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (text.size() > 16384) text.resize(16384);
    return ParseModInfo(text);
}

std::vector<uint8_t> ReadLocalModImage(const fs::path& mod_dir, const ModInfo& info) {
    std::vector<uint8_t> out;
    if (info.image.empty()) return out;
    const fs::path p = LocalPath(mod_dir, info.image);
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec || size == 0 || size > kMaxImageBytes) return out;
    std::ifstream f(p, std::ios::binary);
    out.resize(size_t(size));
    if (!f.read(reinterpret_cast<char*>(out.data()), std::streamsize(size))) out.clear();
    return out;
}

int CompareVersions(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        auto piece = [](const std::string& s, size_t& k) {
            const size_t start = k;
            while (k < s.size() && s[k] != '.' && s[k] != '-') ++k;
            std::string p = s.substr(start, k - start);
            if (k < s.size()) ++k;
            return p;
        };
        const std::string pa = piece(a, i), pb = piece(b, j);
        const bool na = !pa.empty() && std::all_of(pa.begin(), pa.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
        const bool nb = !pb.empty() && std::all_of(pb.begin(), pb.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
        if (na && nb) {
            const unsigned long long x = std::strtoull(pa.c_str(), nullptr, 10);
            const unsigned long long y = std::strtoull(pb.c_str(), nullptr, 10);
            if (x != y) return x < y ? -1 : 1;
        } else if (pa != pb) {
            return pa < pb ? -1 : 1;
        }
    }
    return 0;
}

std::string FormatBytes(uint64_t b) {
    char out[32];
    if (b >= (1ull << 30))
        std::snprintf(out, sizeof(out), "%.1f GB", double(b) / double(1ull << 30));
    else if (b >= (1ull << 20))
        std::snprintf(out, sizeof(out), "%.1f MB", double(b) / double(1ull << 20));
    else
        std::snprintf(out, sizeof(out), "%.0f KB", double(b) / 1024.0);
    return out;
}

namespace {

// The mods and files of a manifest, without a look at what is here. False, with `error`, when they are more than this game takes.
bool ParseManifest(const std::string& text, std::vector<ServerMod>& mods, std::string& error) {
    // Keyed without letter case: on Windows two names that differ only in case are
    // one folder, and two paths one file.
    std::map<std::string, size_t> index;
    std::set<std::string> taken_paths;
    uint64_t total = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::vector<std::string> f;
        size_t a = pos;
        while (a <= nl) {
            size_t t = text.find('\t', a);
            if (t == std::string::npos || t > nl) t = nl;
            f.push_back(text.substr(a, t - a));
            a = t + 1;
        }
        pos = nl + 1;
        if (f.size() == 5 && f[0] == "mod") {
            if (!ValidModName(f[1]) || index.count(FoldAscii(f[1])) || int(mods.size()) >= kMaxMods)
                continue;
            ServerMod m;
            m.name = f[1];
            m.required = f[2] == "1";
            index[FoldAscii(m.name)] = mods.size();
            mods.push_back(std::move(m));
        } else if (f.size() == 5 && f[0] == "file") {
            auto it = index.find(FoldAscii(f[1]));
            if (it == index.end() || !ValidModPath(f[2]) ||
                !taken_paths.insert(it->first + "/" + FoldAscii(f[2])).second) {
                LARECOMP_APP_WARN("[browser] server mod file rejected: {}/{}", f[1], f[2]);
                continue;
            }
            ModFile mf;
            mf.path = f[2];
            mf.bytes = std::strtoull(f[3].c_str(), nullptr, 10);
            mf.hash = std::strtoull(f[4].c_str(), nullptr, 16);
            if (mf.bytes > kMaxFileBytes || total + mf.bytes > kMaxTotalBytes) {
                error = "the server's mods are larger than this game accepts";
                return false;
            }
            total += mf.bytes;
            mods[it->second].files.push_back(std::move(mf));
        }
    }
    return true;
}

}  // namespace

bool FetchServerFiles(const std::string& host, uint16_t http_port,
                      const std::function<bool(const std::string& mod, const ModFile& file)>& wanted,
                      std::vector<ServerFile>& files, std::string& error, const std::atomic<bool>* cancel,
                      const download::FetchWait& wait) {
    std::string text;
    std::vector<ServerMod> mods;
    if (!AskFor(host, http_port, kModManifestPath, kMaxManifestBytes, text, cancel, wait, error) ||
        !ParseManifest(text, mods, error))
        return false;
    std::vector<ServerFile> found;
    for (const ServerMod& mod : mods) {
        for (const ModFile& file : mod.files) {
            if (!wanted(mod.name, file)) continue;
            const auto had = std::find_if(files.begin(), files.end(), [&](const ServerFile& f) {
                return f.mod == mod.name && f.file.path == file.path && f.file.bytes == file.bytes && f.file.hash == file.hash;
            });
            if (had != files.end()) {
                found.push_back(*had);
                continue;
            }
            ServerFile got{mod.name, file, {}};
            if (!AskFor(host, http_port, std::string(kModFilePrefix) + UrlEncodePath(mod.name + "/" + file.path),
                        size_t(file.bytes), got.data, cancel, wait, error))
                return false;
            Fnv1a64 hash;
            hash.Add(got.data.data(), got.data.size());
            if (got.data.size() != file.bytes || hash.h != file.hash) {
                error = mod.name + "/" + file.path + " changed on the server";
                return false;
            }
            found.push_back(std::move(got));
        }
    }
    files = std::move(found);
    return true;
}

ModCheck CheckServerMods(const std::string& host, uint16_t http_port, bool with_info, bool with_images,
                         const fs::path& models_dir, const std::atomic<bool>* cancel, const download::FetchWait& wait) {
    ModCheck check;
    std::string text;
    if (!AskFor(host, http_port, kModManifestPath, kMaxManifestBytes, text, cancel, wait, check.error) ||
        !ParseManifest(text, check.mods, check.error))
        return check;

    const fs::path models = models_dir.empty() ? ModelsDir() : models_dir;
    // An empty list is also what a server answers while it is still reading its
    // mods, so it removes nothing.
    if (!check.mods.empty()) {
        std::vector<std::string> offered;
        for (const auto& m : check.mods) offered.push_back(m.name);
        download::DropLeftoversNotOffered(models, host + ":" + std::to_string(http_port), offered);
    }
    for (auto& m : check.mods) {
        const fs::path dir = models / FromUtf8(m.name);
        std::error_code ec;
        const bool exists = fs::is_directory(dir, ec);
        for (auto& f : m.files) {
            m.bytes += f.bytes;
            f.have = exists && LocalFileMatches(LocalPath(dir, f.path), f);
            if (!f.have) m.need_bytes += f.bytes;
        }
        m.state = m.need_bytes == 0 && exists ? ModState::kInstalled : exists ? ModState::kOutdated : ModState::kMissing;
    }
    if (with_info) {
        for (auto& m : check.mods) {
            auto has = [&](const std::string& path) -> const ModFile* {
                for (const auto& f : m.files)
                    if (f.path == path) return &f;
                return nullptr;
            };
            const ModFile* toml = has("mod.toml");
            if (!toml || toml->bytes > 16384) continue;
            std::string text, err;
            bool gone = false;
            if (!AskFor(host, http_port, std::string(kModFilePrefix) + UrlEncodePath(m.name + "/mod.toml"), 16384, text,
                        cancel, wait, err, &gone)) {
                // Asking the rest of a server that has gone would take this long again for each.
                if (gone || (cancel && cancel->load())) break;
                continue;
            }
            m.info = ParseModInfo(text);
            const ModFile* img = m.info.image.empty() ? nullptr : has(m.info.image);
            if (!with_images || !img || img->bytes > kMaxImageBytes) continue;
            std::vector<uint8_t> bytes;
            if (HttpGet(host, http_port, std::string(kModFilePrefix) + UrlEncodePath(m.name + "/" + img->path),
                        [&](const char* d, size_t n) {
                            bytes.insert(bytes.end(), d, d + n);
                            return bytes.size() <= kMaxImageBytes;
                        },
                        nullptr, &err))
                m.image = std::move(bytes);
        }
    }
    check.ok = true;
    return check;
}

// ------------------------------------------------------------ download ---

struct ModDownload::State {
    mutable std::mutex mutex;
    Progress progress;
    std::atomic<bool> cancel{false};
};

namespace {

void SetProgress(ModDownload::State& st, const std::function<void(ModDownload::Progress&)>& fn) {
    std::lock_guard<std::mutex> lk(st.mutex);
    fn(st.progress);
}

// One file of a mod into the staging folder, checked against the manifest.
// `furthest` is how far any try at this file has come.
download::FetchTry FetchModFile(const std::string& host, uint16_t port, const sockaddr_in& address,
                                const std::string& mod, const ModFile& f, const fs::path& dst,
                                ModDownload::State& st, const std::atomic<bool>& stop, download::DownloadLine& line,
                                const std::function<void()>& note_activity, const download::FetchWait& wait,
                                uint64_t& furthest) {
    using Result = download::FetchTry::Result;
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) return {Result::kFailed, "Cannot write " + Utf8(dst) + "."};
    SetProgress(st, [&](ModDownload::Progress& p) { p.current = mod + "/" + f.path; });
    Fnv1a64 h;
    uint64_t got = 0;
    std::string error;
    Result again = Result::kFailed;
    const bool ok = HttpGet(
        host, port, std::string(kModFilePrefix) + UrlEncodePath(mod + "/" + f.path),
        [&](const char* d, size_t n) {
            if (st.cancel.load() || stop.load() || got + n > f.bytes) return false;
            note_activity();
            out.write(d, std::streamsize(n));
            h.Add(d, n);
            got += n;
            if (got > furthest) {
                line.received += got - furthest;
                furthest = got;
            }
            SetProgress(st, [&](ModDownload::Progress& p) {
                p.done += n;
                p.waiting = false;
                p.retrying = false;
            });
            return bool(out);
        },
        nullptr, &error, &address, &again, wait.idle_timeout,
        [&] { return st.cancel.load() || stop.load(); });
    out.close();
    if (!out) return {Result::kFailed, "Cannot finish writing " + Utf8(dst) + "."};
    if (!ok) {
        // The next try fetches the whole file.
        SetProgress(st, [&](ModDownload::Progress& p) { p.done -= got; });
        return {again, error};
    }
    if (got != f.bytes || h.h != f.hash)
        return {Result::kFailed, mod + "/" + f.path + " arrived damaged (size or hash differ)"};
    return {};
}

// Takes `f` from what an earlier download left, when its hash is the server's.
bool TakeLeftover(const std::vector<download::ModLeftover>& leftovers, const ModFile& f, const fs::path& dst) {
    for (const auto& leftover : leftovers) {
        const fs::path src = LocalPath(leftover.path / "files", f.path);
        std::error_code ec;
        if (!fs::is_regular_file(fs::symlink_status(src, ec)) || fs::file_size(src, ec) != f.bytes || ec) continue;
        // A link costs no second copy; not every drive has them.
        fs::create_hard_link(src, dst, ec);
        if (ec) fs::copy_file(src, dst, ec);
        if (!ec && ReadFileHash(dst) == f.hash) return true;
        fs::remove(dst, ec);
    }
    return false;
}

// `address` is the server's, looked up once by the first mod that needs it.
bool DownloadMod(const std::string& host, uint16_t port, const ServerMod& mod, ModDownload::State& st,
                 const fs::path& models, std::optional<sockaddr_in>& address, download::DownloadLine& line,
                 const download::FetchWait& wait, std::string& error) {
    std::error_code ec;
    const auto root = fs::absolute(models, ec);
    if (ec) {
        error = "Cannot resolve the mod folder (" + ec.message() + ").";
        return false;
    }
    const auto final_dir = root / FromUtf8(mod.name);
    download::SweepStaleModDownloads(root, mod.name);
    error = download::RestorePendingMod(final_dir);
    if (!error.empty()) return false;

    download::ModDownloadAttempt attempt(final_dir, ec);
    if (ec) {
        error = "Cannot create download staging for " + mod.name + " (" + ec.message() + ").";
        return false;
    }
    attempt.SetServer(host + ":" + std::to_string(port));
    auto leftovers = download::FindModLeftovers(root, mod.name);
    std::erase_if(leftovers, [&](const download::ModLeftover& l) { return l.path == attempt.StagedDir().parent_path(); });
    // Folders and the files already here or fetched before first, one at a time;
    // what is left is fetched.
    std::vector<std::pair<const ModFile*, fs::path>> wanted;
    for (const auto& f : mod.files) {
        if (st.cancel.load()) {
            error = "cancelled";
            return false;
        }
        attempt.NoteActivity();
        const auto dst = LocalPath(attempt.StagedDir(), f.path);
        fs::create_directories(dst.parent_path(), ec);
        if (ec) {
            error = "Cannot create " + Utf8(dst.parent_path()) + " (" + ec.message() + ").";
            return false;
        }
        if (f.have) {
            SetProgress(st, [&](ModDownload::Progress& p) { p.current = mod.name + "/" + f.path; });
            // Verify the copy because the active file may have changed since the manifest check.
            if (fs::copy_file(LocalPath(final_dir, f.path), dst, fs::copy_options::none, ec) &&
                fs::file_size(dst, ec) == f.bytes && !ec && ReadFileHash(dst) == f.hash) {
                SetProgress(st, [&](ModDownload::Progress& p) { p.done += f.bytes; });
                continue;
            }
            fs::remove(dst, ec);
            if (ec) {
                error = "Cannot discard the incomplete copy at " + Utf8(dst) + " (" + ec.message() + ").";
                return false;
            }
        }
        if (TakeLeftover(leftovers, f, dst)) {
            attempt.Verified(dst);
            SetProgress(st, [&](ModDownload::Progress& p) { p.done += f.bytes; });
            continue;
        }
        wanted.emplace_back(&f, dst);
    }
    // What could be used is staged now. A staging folder that was not given up
    // may belong to a download still running, so only the sweep removes those.
    for (const auto& leftover : leftovers) {
        if (leftover.kept) fs::remove_all(leftover.path, ec);
    }
    if (!wanted.empty()) {
        if (!address) {
            sockaddr_in found{};
            if (!Resolve(host, port, &found, &error)) return false;
            address = found;
        }
        std::mutex activity;
        const std::function<void()> note_activity = [&] {
            std::lock_guard<std::mutex> lock(activity);
            attempt.NoteActivity();
        };
        std::vector<uint64_t> furthest(wanted.size());
        std::vector<char> fetched(wanted.size());
        const auto fetch = [&](size_t i, const std::atomic<bool>& stop) {
            auto tried = FetchModFile(host, port, *address, mod.name, *wanted[i].first, wanted[i].second, st, stop, line,
                                      note_activity, wait, furthest[i]);
            fetched[i] = tried.result == download::FetchTry::Result::kDone;
            return tried;
        };
        // The staging folder stays fresh however long the server stays busy.
        const auto waiting = [&] {
            note_activity();
            SetProgress(st, [](ModDownload::Progress& p) {
                p.waiting = true;
                p.retrying = false;
            });
        };
        const auto trouble = [&](const std::string& why, bool new_burst) {
            SetProgress(st, [](ModDownload::Progress& p) {
                p.retrying = true;
                p.waiting = false;
            });
            if (new_burst) LARECOMP_APP_WARN("[browser] mod {} download: {}; trying again", mod.name, why);
        };
        error = download::FetchFiles(wanted.size(), download::kModDownloadStreams, st.cancel, line, fetch, waiting,
                                     wait, trouble);
        for (size_t i = 0; i < wanted.size(); ++i) {
            if (fetched[i]) attempt.Verified(wanted[i].second);
        }
        if (!error.empty()) return false;
    }
    if (st.cancel.load()) {
        error = "cancelled";
        return false;
    }
    error = download::PublishDownloadedMod(attempt, final_dir);
    if (!error.empty()) return false;
    LARECOMP_APP_INFO("[browser] mod {} installed ({} files, {})", mod.name, mod.files.size(), FormatBytes(mod.bytes));
    return true;
}

}  // namespace

ModDownload::ModDownload(std::string host, uint16_t http_port, std::vector<ServerMod> mods, fs::path models_dir,
                         const download::FetchWait& wait)
    : state_(std::make_shared<State>()) {
    uint64_t total = 0;
    for (const auto& m : mods) total += m.bytes;
    state_->progress.total = total;
    auto st = state_;
    std::thread([st, host = std::move(host), http_port, mods = std::move(mods), models_dir = std::move(models_dir), wait] {
        std::string error;
        bool ok = true;
        std::optional<sockaddr_in> address;
        download::DownloadLine line;
        for (const auto& m : mods) {
            const fs::path models = models_dir.empty() ? ModelsDir() : models_dir;
            if (!DownloadMod(host, http_port, m, *st, models, address, line, wait, error)) {
                ok = false;
                break;
            }
        }
        if (!ok) LARECOMP_APP_WARN("[browser] mod download failed: {}", error);
        SetProgress(*st, [&](Progress& p) {
            p.finished = true;
            p.failed = !ok;
            p.error = error;
        });
    }).detach();
}

ModDownload::~ModDownload() { state_->cancel.store(true); }

void ModDownload::Cancel() { state_->cancel.store(true); }

ModDownload::Progress ModDownload::Get() const {
    std::lock_guard<std::mutex> lk(state_->mutex);
    return state_->progress;
}

}  // namespace larecomp::browser

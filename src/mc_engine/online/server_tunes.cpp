#ifndef REXGLUE_HAS_XEO3_TARGET
#include "server_tunes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>

#include <rex/platform/file.h>

#include "larecomp_log.h"
#include "mc_engine/modloader/modloader.h"
#include "mc_engine/modloader/modsbrowser/mod_download.h"
#include "mc_engine/modloader/modsbrowser/mod_path_rules.h"
#include "mc_engine/modloader/stock_cars.h"
#include "name_resolver_game.h"
#include "online_enabled.h"
#include "relay_info.h"
#include "server_browser/browser_client.h"
#include "server_tunes_rules.h"
#include "settings/immortal.h"
#include "system_link.h"

namespace larecomp::server_tunes {
namespace {

namespace fs = std::filesystem;
using browser::FoldAscii;
using browser::ServerFile;
using stock_physics::FileImage;

constexpr std::chrono::seconds kRetries[] = {std::chrono::seconds(3), std::chrono::seconds(10), std::chrono::seconds(30),
                                             std::chrono::seconds(60)};

// How often the server is asked again while in a room: its operator can change its mods under a room that goes on.
constexpr std::chrono::minutes kAskAgain{3};

struct Shared {
    std::mutex mutex;
    std::condition_variable wake;
    std::string host;        // of the server to ask; empty for none
    uint16_t port = 0;
    uint64_t request = 0;    // counts what the worker is asked for
    std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<const Tunes> tunes = std::make_shared<const Tunes>();
    bool settled = true;
    bool started = false;
};
Shared& g_shared = larecomp::Leak<Shared>();

// The mod folder a file of the mod archive came from, lower case.
std::string FolderOf(const fs::path& file, const fs::path& root) {
    const fs::path inside = file.lexically_relative(root);
    if (inside.empty() || inside.begin() == inside.end()) return {};
    const std::u8string name = inside.begin()->u8string();
    return FoldAscii(std::string(name.begin(), name.end()));
}

// Whether the car installed here is one the server's file is for: it comes from the folder of the server's mod, whatever has
// been done to the file since, or it has the same physics under another folder's name.
bool InstalledHere(const std::string& car, const std::string& mod, std::vector<uint8_t>& server, const fs::path& root) {
    const fs::path local = mc::modloader::ModRawFile(TunePath(car));
    if (local.empty()) return false;
    if (FolderOf(local, root) == FoldAscii(mod)) return true;
    std::vector<uint8_t> own;
    if (!mc::modloader::ReadModTune(local, own)) return false;
    return SamePhysics(own, server);
}

std::shared_ptr<const Tunes> Pick(const std::vector<ServerFile>& files) {
    const fs::path root = mc::modloader::ModRootDir(rex::platform::GetExecutableFolder());
    auto tunes = std::make_shared<Tunes>();
    std::map<std::string, bool> by_folder;
    for (const ServerFile& file : files) {
        const std::string car = CarOfTune(file.file.path);
        if (car.empty()) continue;
        const std::string label = file.mod + "/" + file.file.path;
        std::vector<uint8_t> data;
        std::string error;
        if (!mc::modloader::UnpackModTune({file.data.begin(), file.data.end()}, data, error)) {
            LARECOMP_APP_WARN("[server-physics] {}: {}; not used", label, error);
            continue;
        }
        if (!stock_physics::Sound(FileImage{data}, FileImage{data}.root())) {
            LARECOMP_APP_WARN("[server-physics] {}: its parts lie over each other or are missing; not used", label);
            continue;
        }
        if (!InstalledHere(car, file.mod, data, root)) continue;
        const bool folder = FolderOf(mc::modloader::ModRawFile(TunePath(car)), root) == FoldAscii(file.mod);
        if (tunes->contains(car) && (by_folder[car] || !folder)) continue;
        by_folder[car] = folder;
        (*tunes)[car] = Tune{file.mod, std::move(data), RatingOf(car, file.mod, files)};
    }
    return tunes;
}

// One full look at the server. False when it, or a file of it, could not be read.
bool Ask(const std::string& host, uint16_t port, std::vector<ServerFile>& files, const std::atomic<bool>& cancel,
         std::string& error) {
    const browser::ServerView view = browser::QueryServerNow(host, port);
    if (!view.answered && !view.legacy) {
        error = "it does not answer";
        return false;
    }
    if (!view.http_port || view.mods_required + view.mods_optional == 0) {
        files.clear();
        return true;
    }
    Budget budget;
    return browser::FetchServerFiles(
        host, view.http_port,
        [&](const std::string&, const browser::ModFile& file) { return budget.Take(file.path, file.bytes); }, files, error,
        &cancel);
}

void Work() {
    std::vector<ServerFile> files;
    std::string asked_host;
    uint16_t asked_port = 0;
    uint64_t done = 0;
    size_t failures = 0;
    std::unique_lock<std::mutex> lock(g_shared.mutex);
    for (;;) {
        const auto asked = [&] { return g_shared.request != done; };
        if (failures)
            g_shared.wake.wait_for(lock, kRetries[std::min(failures, std::size(kRetries)) - 1], asked);
        else
            g_shared.wake.wait(lock, asked);
        const uint64_t request = g_shared.request;
        const std::string host = g_shared.host;
        const uint16_t port = g_shared.port;
        const auto cancel = g_shared.cancel;
        if (host != asked_host || port != asked_port) {
            files.clear();
            failures = 0;
            asked_host = host;
            asked_port = port;
        }
        if (host.empty()) {
            done = request;
            failures = 0;
            continue;
        }
        lock.unlock();
        std::string error;
        const bool ok = Ask(host, port, files, *cancel, error);
        std::shared_ptr<const Tunes> tunes;
        if (ok) tunes = Pick(files);
        lock.lock();
        done = request;
        if (cancel->load()) continue;  // another server since
        g_shared.settled = true;
        if (!ok) {
            if (failures++ == 0)
                LARECOMP_APP_WARN("[server-physics] {}:{}: the physics of its mods could not be read ({}); asking again", host,
                                  port, error);
            continue;
        }
        failures = 0;
        if (SameTunes(*tunes, *g_shared.tunes)) continue;
        for (const auto& [car, tune] : *tunes)
            LARECOMP_APP_INFO("[server-physics] {}: allowed in rooms of {}:{} with the physics of its mod {}", car, host, port,
                              tune.mod);
        g_shared.tunes = std::move(tunes);
    }
}

// The server the game's sockets are on. Taken when they come up and kept until they go: the setting can be written at any
// time, and a server that only the setting names has no say in the rooms of this one.
struct Link {
    std::string host;
    uint16_t port = 0;
};
Link& g_link = larecomp::Leak<Link>();
uint32_t g_room = 0;
uint32_t g_idle = 0;  // frames without a server
bool g_session = false;
std::chrono::steady_clock::time_point g_asked;

std::string Address(const Link& link) { return link.host + ":" + std::to_string(link.port); }

}  // namespace

void Tick() {
    const auto connected = [] { return SystemLinkOnlineConnected() && SystemLinkOnlinePending() == 0; };
    Link next = g_link;
    if (!next.host.empty() && (!online::ClientIsOn(Address(next)) || !connected())) next = {};
    // The client is asked first: before it has been given an address, the network of the start is still coming up.
    if (next.host.empty() && (!g_link.host.empty() || ++g_idle % 15 == 0) && OnlineEnabled()) {
        relay_info::ConfiguredServer(next.host, next.port);
        if (!online::ClientIsOn(Address(next)) || !connected()) next = {};
    }
    const bool moved = next.host != g_link.host || next.port != g_link.port;
    // A new room asks again: the server's mods may be others than when the game connected.
    const bool session = SystemLinkSessionUp();
    const uint32_t room = online::room_generation.Current();
    const bool entered = session && (!g_session || room != g_room);
    g_session = session;
    g_room = room;
    const auto now = std::chrono::steady_clock::now();
    const bool due = entered || (session && now - g_asked >= kAskAgain);
    if (!moved && !(due && !next.host.empty())) return;
    g_asked = now;
    g_link = next;
    std::lock_guard<std::mutex> lock(g_shared.mutex);
    if (moved) {
        g_shared.cancel->store(true);
        g_shared.cancel = std::make_shared<std::atomic<bool>>(false);
        if (!g_shared.tunes->empty()) g_shared.tunes = std::make_shared<const Tunes>();
        g_shared.settled = next.host.empty();
    }
    g_shared.host = next.host;
    g_shared.port = next.port;
    ++g_shared.request;
    if (!g_shared.started) {
        g_shared.started = true;
        std::thread(Work).detach();
    }
    g_shared.wake.notify_all();
}

std::shared_ptr<const Tunes> Current() {
    std::lock_guard<std::mutex> lock(g_shared.mutex);
    return g_shared.tunes;
}

bool Settled() {
    std::lock_guard<std::mutex> lock(g_shared.mutex);
    return g_shared.settled;
}

}  // namespace larecomp::server_tunes
#endif  // REXGLUE_HAS_XEO3_TARGET

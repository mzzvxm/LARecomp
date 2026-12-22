#include "browser_client.h"

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>

#include "settings/larecomp_settings.h"

#include "../relay_info.h"
#include "../online_enabled.h"
#include "browser_refresh_policy.h"

// The network side (who is asked, how, what the answers mean) is browser_query.cpp, shared with
// larecomp_online_tool; this file is the game's: it reads the three addresses from the settings and keeps the
// snapshot the window reads.

namespace larecomp::browser {
namespace {

using Clock = std::chrono::steady_clock;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

}  // namespace

// One relay asked once, here and now, through the same query the list uses (browser_query.cpp), without its icon.
ServerView QueryServerNow(const std::string& host, uint16_t port) {
    Target t;
    t.host = host;
    t.port = port;
    t.address = host + ":" + std::to_string(port);
    Options opts;
    opts.fetch_icons = false;
    std::vector<uint8_t> no_icon;
    return QueryServer(t, 0, opts, no_icon);
}

struct Client::State {
    mutable std::mutex mutex;
    std::condition_variable wake;
    bool stop = false;
    bool refresh_asked = true;    // set by Refresh() and the first call to SetAutoRefresh(true): a refresh the player wanted
    bool auto_refresh = false;
    Snapshot snapshot;
    std::map<std::string, uint32_t> icon_crcs;  // address -> crc already fetched
    std::vector<IconUpdate> icons;
};

namespace {

void Worker(std::shared_ptr<Client::State> st) {
    // The automatic refresh is due at `next_auto_ms` (steady clock); it moves out with every refresh, by the policy.
    RefreshPolicy policy;
    MasterCache<MasterAnswer> master_cache;
    std::mt19937 rng{std::random_device{}()};
    int64_t next_auto_ms = 0;
    for (;;) {
        bool manual = false;
        {
            std::unique_lock<std::mutex> lk(st->mutex);
            st->wake.wait_for(lk, std::chrono::milliseconds(500), [&] {
                return st->stop || st->refresh_asked || (st->auto_refresh && NowMs() >= next_auto_ms);
            });
            if (st->stop) return;
            if (!st->refresh_asked && !(st->auto_refresh && NowMs() >= next_auto_ms)) continue;
            manual = st->refresh_asked;
            st->refresh_asked = false;
            st->snapshot.refreshing = true;
            ++st->snapshot.generation;
        }

        // Who to ask: the master's list, the player's own, the current relay.
        Sources sources;
        sources.master = larecomp::cvar::GetFlagByName("online_master_server");
        sources.favorites = larecomp::cvar::GetFlagByName("server_browser_servers");
        {
            std::string host;
            uint16_t port = 0;
            relay_info::ConfiguredServer(host, port);
            if (!larecomp::cvar::GetFlagByName("mcla_online_server").empty())
                sources.current = host + ":" + std::to_string(port);
        }

        std::map<std::string, uint32_t> known;
        {
            std::lock_guard<std::mutex> lk(st->mutex);
            known = st->icon_crcs;
        }
        if (!larecomp::OnlineEnabled()) {
            next_auto_ms = NowMs() + RefreshPolicy::kOfflineMs;
            std::lock_guard<std::mutex> lk(st->mutex);
            st->snapshot.master_status = "Online is off. Turn it on in SYSTEM LINK.";
            st->snapshot.servers.clear();
            st->snapshot.refreshing = false;
            ++st->snapshot.generation;
            continue;
        }
        // A refresh the player asked for asks the master itself; an automatic one reuses the list of the last minute.
        Options options;
        options.fetch_master = [&](const std::string& address) {
            if (const MasterAnswer* hit = master_cache.Find(address, NowMs(), manual)) return *hit;
            MasterAnswer fresh = FetchMaster(address, Options{});
            if (fresh.ok) master_cache.Store(address, fresh, NowMs());
            return fresh;
        };
        Collected got = Collect(sources, options, known);
        {
            bool answered = got.servers.empty();
            for (const ServerView& v : got.servers) answered = answered || v.answered;
            const bool master_bad = got.master.state == MasterStatus::State::kUnreachable ||
                                    got.master.state == MasterStatus::State::kHttpError;
            policy.Finished(answered && !master_bad);
            next_auto_ms = NowMs() + policy.AutoDelayMs(uint32_t(rng()));
        }
        std::vector<ServerView>& results = got.servers;
        std::vector<std::vector<uint8_t>>& icons = got.icons;
        std::string master_status = got.master.text;
        // Blank (empty, or only spaces) is no list: the browser shows the saved servers and the current one. Collect decides, so the
        // window and the online tool agree on what blank is.
        if (got.master.state == MasterStatus::State::kNotSet && !got.master.via_favorites)
            master_status = "no server list set (online_master_server)";

        std::lock_guard<std::mutex> lk(st->mutex);
        for (size_t k = 0; k < results.size(); ++k) {
            if (icons[k].empty()) continue;
            st->icon_crcs[results[k].address] = results[k].icon_crc;
            st->icons.push_back({results[k].address, results[k].icon_crc, std::move(icons[k])});
        }
        st->snapshot.servers = std::move(results);
        st->snapshot.master_status = master_status;
        st->snapshot.refreshing = false;
        ++st->snapshot.generation;
    }
}

}  // namespace

Client::Client() : state_(std::make_shared<State>()) { std::thread(Worker, state_).detach(); }

Client::~Client() {
    std::lock_guard<std::mutex> lk(state_->mutex);
    state_->stop = true;
    state_->wake.notify_all();
}

void Client::Refresh() {
    std::lock_guard<std::mutex> lk(state_->mutex);
    state_->refresh_asked = true;
    state_->wake.notify_all();
}

void Client::SetAutoRefresh(bool on) {
    std::lock_guard<std::mutex> lk(state_->mutex);
    if (on && !state_->auto_refresh) state_->refresh_asked = true;
    state_->auto_refresh = on;
    state_->wake.notify_all();
}

Snapshot Client::Take() const {
    std::lock_guard<std::mutex> lk(state_->mutex);
    return state_->snapshot;
}

std::vector<IconUpdate> Client::TakeIcons() {
    std::vector<IconUpdate> out;
    std::lock_guard<std::mutex> lk(state_->mutex);
    out.swap(state_->icons);
    return out;
}

}  // namespace larecomp::browser

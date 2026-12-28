// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The copy of the friend list on the website, for a player who turned it on. No
// network, no SDK: friends.cpp sends what Tick() gives and hands back the answer.
//
//   POST <site>/api/game/v1/friends, text/plain
//     sig=<the player's signature over LRID-site-friends-v1|<site host>|<the rest>>
//     op=sync|stop  pubkey  nick  time, and for sync
//     done  start  live  code  add  see  join  doing  seen,
//     then one line per player, tabs between: f|s|i|b  id  flags  activity
//     last_seen  car  nick; and w  code for each friend code still looked for.
//     A friend who does not share with the website too goes with a name and nothing
//     else: whether they are online, what they do and their car stay here.
//   status=ok|old|stopped|not_registered|bad_clock, server_time=, then one line
//     per change the player made on the website: w  number  verb  target  value.
//
// This PC owns the list. The website gets a copy and leaves requests, of which only
// the verbs of List::TakeWish exist, each checked against the list as it is now: it
// cannot join, invite, turn sharing on, or put a player on the list as a friend who
// has not agreed. The site's name is signed, so a request is worth nothing elsewhere,
// and its time only grows, so an old one is worth nothing there either.
//

#include <algorithm>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "../identity/site_link_core.h"
#include "friends_list.h"

namespace larecomp::friends {

constexpr char kSiteFriendsPath[] = "/api/game/v1/friends";
constexpr size_t kSiteFriendsMostAnswer = 16 * 1024;

struct SiteWish {
    int64_t id = 0;
    std::string verb, target, value;
};

struct SiteAnswer {
    std::string status;  // empty: not an answer of the website
    int64_t server_time = 0;
    std::vector<SiteWish> wishes;
};

// Read whole or not at all.
inline SiteAnswer ReadSiteAnswer(const std::string& body) {
    constexpr size_t kMostWishes = 50;
    SiteAnswer out;
    int64_t last = 0;
    std::istringstream in(body);
    for (std::string line; std::getline(in, line);) {
        if (line.find('\t') == std::string::npos) {
            if (line.rfind("status=", 0) == 0 && out.status.empty()) out.status = line.substr(7);
            if (line.rfind("server_time=", 0) == 0) out.server_time = identity::ParseServerTime(line.substr(12));
            continue;
        }
        std::vector<std::string> f(1);
        for (const char c : line) {
            if (c == '\t')
                f.emplace_back();
            else if (c < 32 || c > 126)
                return {};
            else
                f.back() += c;
        }
        if (f.size() != 5 || f[0] != "w" || f[1].empty() || f[1].size() > 16 || f[2].size() > 16 || f[3].size() > 64 ||
            f[4].size() > 32 || f[1].find_first_not_of("0123456789") != std::string::npos ||
            out.wishes.size() >= kMostWishes) {
            return {};
        }
        SiteWish w{std::strtoll(f[1].c_str(), nullptr, 10), f[2], f[3], f[4]};
        if (w.id <= last) return {};
        last = w.id;
        out.wishes.push_back(std::move(w));
    }
    return out;
}

// What a sync says after its time: the same text means nothing changed.
inline std::string SiteListText(const List& list, bool live) {
    std::ostringstream out;
    const std::string code = list.code_enabled ? CleanCode(list.my_code) : std::string();
    out << "done=" << list.site_done << "\nstart=" << list.site_start << "\nlive=" << live << "\ncode=" << code
        << "\nadd=" << list.AddPolicy() << "\nsee="
        << (list.visibility == Visibility::kOnline        ? "friends"
            : list.visibility == Visibility::kSessionOnly ? "session"
                                                          : "nobody")
        << "\njoin="
        << (list.policy == JoinPolicy::kFriends      ? "friends"
            : list.policy == JoinPolicy::kInviteOnly ? "invite"
                                                     : "nobody")
        << "\ndoing=" << list.show_presence << "\nseen=" << list.show_last_seen << '\n';
    size_t sent[4] = {};
    constexpr size_t kMost[4] = {kMaxFriends, kMaxPendingOut, 50, kMaxBlocked};
    const auto row = [&](int kind, const Id& id, const std::string& nick, const List::Live* l, bool favorite,
                         int64_t last_seen, bool on_site) {
        if (id == list.self || sent[kind]++ >= kMost[kind]) return;
        const uint16_t flags = l ? l->flags : 0;
        const std::string car = l ? l->car.substr(0, kCarSize - 1) : std::string();
        out << "fsib"[kind] << '\t' << List::Hex(id) << '\t'
            << (favorite ? 1 : 0) + (flags & kOnline ? 2 : 0) + (flags & kRoomOpen ? 4 : 0) + (on_site ? 8 : 0) << '\t'
            << (l && (flags & kOnline) ? int(l->activity) : 0) << '\t' << std::max<int64_t>(last_seen, 0) << '\t' << car
            << '\t' << List::Clean(nick.data(), nick.size()) << '\n';
    };
    for (const auto& [id, c] : list.contacts) {
        const auto l = c.on_site ? list.live.find(id) : list.live.end();
        if (c.kind == Kind::kFriend)
            row(0, id, c.nick, l == list.live.end() ? nullptr : &l->second, c.favorite, c.on_site ? c.last_seen : 0,
                c.on_site);
        if (c.kind == Kind::kPendingOut) row(1, id, c.nick, nullptr, false, 0, false);
        if (c.kind == Kind::kBlocked) row(3, id, c.nick, nullptr, false, 0, false);
    }
    for (const auto& [id, l] : list.live)
        if ((l.flags & kIncoming) && !list.contacts.count(id)) row(2, id, l.nick, nullptr, false, 0, false);
    for (const std::string& c : list.codes) out << "w\t" << c << '\n';
    return out.str();
}

inline std::string SiteFriendsBody(const identity::SiteAddress& site, const identity::KeyPair& keys, const char* op,
                                   const std::string& nick, int64_t time, const std::string& list_text) {
    const std::string payload = std::string("op=") + op + "\npubkey=" + identity::ToHex(keys.pub, sizeof(keys.pub)) +
                                "\nnick=" + nick + "\ntime=" + std::to_string(time) + "\n" + list_text;
    uint8_t sig[64];
    identity::Sign(sig, keys, "LRID-site-friends-v1|" + site.authority + "|" + payload);
    return "sig=" + identity::ToHex(sig, sizeof(sig)) + "\n" + payload;
}

// When to send, and what an answer does to the list. One request at a time.
class SiteShare {
 public:
    enum class State { kOff, kAsking, kShared, kNotRegistered, kNoAnswer, kNotThere, kClock, kStopped };
    static constexpr int64_t kEveryMs = 60000, kChangedMs = 15000, kMostWaitMs = 15 * 60000;

    State state() const { return state_; }
    bool waiting() const { return waiting_; }

    // The body to send now, if any. `unix_now` in seconds, `ms` on a clock that only goes forward.
    std::optional<std::string> Tick(const List& list, const identity::SiteAddress& site, const identity::KeyPair& keys,
                                    const std::string& nick, bool live, int64_t unix_now, int64_t ms) {
        const int want = list.share_site ? 1 : list.site_stop ? 2 : 0;
        // Turned on or off just now: at once.
        if (want != want_) {
            if (want == 1) state_ = State::kAsking;
            if (want != 1 && state_ != State::kStopped) state_ = State::kOff;
            want_ = want;
            due_ = ms;
            tries_ = 0;
        }
        if (waiting_ || !want) return std::nullopt;
        std::string text;
        if (want == 1) {
            text = SiteListText(list, live);
            const bool changed = !tries_ && text != sent_ && ms - sent_ms_ >= kChangedMs;
            if (ms < due_ && !changed) return std::nullopt;
        } else if (ms < due_) {
            return std::nullopt;
        }
        time_ = std::max(unix_now + clock_off_, time_ + 1);
        waiting_ = true;
        stopping_ = want == 2;
        started_ = list.site_start;
        sent_ms_ = ms;
        std::string body = SiteFriendsBody(site, keys, stopping_ ? "stop" : "sync", nick, time_, text);
        sent_ = std::move(text);
        return body;
    }

    // The website's changes, to be carried out with Apply(); empty when there are none, or the list is not shared
    // any more. `http` = 0 when it did not answer.
    std::vector<SiteWish> Take(List& list, long http, const std::string& body, int64_t unix_now, int64_t ms,
                               std::vector<std::string>& said) {
        std::vector<SiteWish> todo = TakeAnswer(list, http, body, unix_now, ms, said);
        // Turned on or off while this one was out: that does not wait.
        if (stopping_ != (want_ == 2)) due_ = ms, tries_ = 0;
        return todo;
    }

    // The numbers go into the same file as the list, so a change is never carried out twice.
    static void Apply(List& list, const std::vector<SiteWish>& wishes, int64_t unix_now, std::vector<std::string>& said) {
        std::vector<std::string> did;
        for (const SiteWish& w : wishes) {
            std::string one;
            list.TakeWish(w.verb, w.target, w.value, unix_now, one);
            if (!one.empty()) did.push_back(std::move(one));
            list.site_done = w.id;
            list.dirty = true;
        }
        if (did.size() > 3)
            said.push_back(std::to_string(did.size()) + " changes to your friends.");
        else
            for (std::string& one : did) said.push_back(one + ".");
    }

 private:
    std::vector<SiteWish> TakeAnswer(List& list, long http, const std::string& body, int64_t unix_now, int64_t ms,
                                     std::vector<std::string>& said) {
        waiting_ = false;
        const SiteAnswer a = ReadSiteAnswer(body);
        const auto again = [&](State s, int64_t first) {
            if (!stopping_ && want_ == 1) state_ = s;
            due_ = ms + std::min(kMostWaitMs, first << std::min(tries_, 4));
            ++tries_;
        };
        const auto set_clock = [&] {
            if (a.server_time) clock_off_ = a.server_time - unix_now;
        };
        if (http == 404) {
            again(State::kNotThere, kMostWaitMs);
            return {};
        }
        if (a.status == "bad_clock" || a.status == "old") {
            // The website's clock counts; the first try with it goes out at once.
            const bool first = a.server_time && !tries_;
            set_clock();
            again(State::kClock, first ? 1000 : kEveryMs);
            return {};
        }
        if (a.status == "not_registered") {
            if (stopping_) {
                Stopped(list);
                return {};
            }
            again(State::kNotRegistered, kEveryMs);
            return {};
        }
        if (http != 200 || (a.status != "ok" && a.status != "stopped")) {
            again(State::kNoAnswer, kEveryMs);
            return {};
        }
        tries_ = 0;
        due_ = ms + kEveryMs;
        if (stopping_) {
            Stopped(list);
            return {};
        }
        if (!list.share_site) return {};  // turned off meanwhile
        if (a.status == "stopped") {
            if (list.site_start) {  // turned on again meanwhile
                due_ = ms;
                return {};
            }
            list.share_site = false;
            list.dirty = list.sync_now = true;
            state_ = State::kStopped;
            said.push_back("your friends are not shared any more: you stopped it on the website.");
            return {};
        }
        if (started_ && list.site_start) list.site_start = false, list.dirty = true, sent_.clear();
        state_ = State::kShared;
        // A number from the future would make the game deaf to every later change.
        const int64_t latest = (unix_now + clock_off_ + 86400) * 1000000;
        std::vector<SiteWish> todo;
        for (const SiteWish& w : a.wishes)
            if (w.id > list.site_done && w.id <= latest) todo.push_back(w);
        return todo;
    }

    void Stopped(List& list) {
        if (want_ == 2 && list.site_stop) list.site_stop = false, list.dirty = true;
        tries_ = 0;
    }

    State state_ = State::kOff;
    int want_ = 0;  // 1 share, 2 tell the website to stop
    bool waiting_ = false, stopping_ = false, started_ = false;
    int tries_ = 0;
    int64_t due_ = 0, sent_ms_ = 0, time_ = 0, clock_off_ = 0;
    std::string sent_;
};

}  // namespace larecomp::friends

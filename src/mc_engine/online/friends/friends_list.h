// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The player's own friend list: what is kept on this PC, what the relay is told,
// and what the relay's answers change. No SDK, no sockets, no threads
// (friends.cpp has those), so the test drives it against the relay's side.
//

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "../protocol/friends_protocol.h"

namespace larecomp::friends {

using Id = std::array<uint8_t, kIdSize>;

enum class Kind : uint8_t { kFriend = 1, kPendingOut = 2, kBlocked = 3, kDeclined = 4 };

struct Contact {
    Kind kind = Kind::kFriend;
    std::string nick;
    bool favorite = false;
    int64_t since = 0;      // unix seconds
    int64_t last_seen = 0;  // 0 = never, or the friend does not share it
    std::string via;        // kPendingOut: the friend code it was asked with
    bool on_site = false;   // shared with the website too when last seen
};

struct Recent {
    std::string nick;
    int64_t when = 0;
    bool guest = false;  // had no identity: cannot be added
};

// The list's file, next to the save folders; `fingerprint` names the identity key.
inline std::string ListFileName(const std::string& fingerprint) {
    std::string safe;
    for (char c : fingerprint)
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) safe += c;
    return "friends_" + safe + ".v1";
}

struct Event {
    enum class Type { kAccepted, kRequest, kInvite, kOnline };
    Type type;
    std::string nick;
};

// What the list reports again for everybody once it has been cleared for a change of server: not news then.
inline bool ReportedAgainAfterAMove(Event::Type type) {
    return type == Event::Type::kOnline || type == Event::Type::kInvite || type == Event::Type::kRequest;
}

struct Command {
    std::string reply;          // what to show
    std::optional<Op> op;       // an action to send
    Id target{};
};

class List {
 public:
    static constexpr size_t kMaxRecents = 50;
    static constexpr int64_t kRecentSeconds = 30 * 24 * 3600;

    Visibility visibility = Visibility::kOnline;
    JoinPolicy policy = JoinPolicy::kFriends;
    bool inbox_open = true, code_enabled = true, show_last_seen = false;
    uint32_t code_epoch = 0;
    bool show_presence = true;
    Activity activity = Activity::kUnknown;  // what this player is doing, not saved
    std::string car;
    std::string about, favorite_car;  // this player's card (CleanText)
    bool show_pictures = true;         // friends' pictures, on this PC
    bool code_only = false;  // requests only from who gave my code (the relay refuses the others)
    bool by_name = true;     // the website may take requests by name, while the list is shared with it
    // The copy on the website (site_friends_core.h).
    bool share_site = false;
    bool site_start = false;  // turned on by the player: also after it was stopped on the website
    bool site_stop = false;   // turned off, and the website has not heard of it
    int64_t site_done = 0;    // the last change from the website that was carried out
    std::map<Id, Contact> contacts;
    std::set<std::string> codes;  // friend codes waiting to be found online
    std::map<Id, Recent> recents;

    // From the relay, not saved.
    struct Live {
        std::string nick;
        uint16_t flags = 0;
        Activity activity = Activity::kUnknown;
        std::string car;
    };
    std::map<Id, Live> live;
    std::string my_code;
    bool dirty = false;

    static std::string Hex(const Id& id) {
        static const char* kHex = "0123456789abcdef";
        std::string s;
        for (uint8_t b : id) s += kHex[b >> 4], s += kHex[b & 15];
        return s;
    }
    static bool FromHexId(const std::string& s, Id& out) {
        if (s.size() != 2 * kIdSize) return false;
        for (size_t i = 0; i < s.size(); ++i) {
            const char c = s[i];
            const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (v < 0) return false;
            out[i / 2] = static_cast<uint8_t>(i % 2 ? out[i / 2] | v : v << 4);
        }
        return true;
    }
    // Stands in for a name that is not known.
    static constexpr const char* kNoName = "Player";
    // Printable ASCII only: it is shown and written to the list file.
    static std::string Clean(const char* field, size_t size) {
        std::string s;
        for (size_t i = 0; i < size && i < kNickSize - 1 && field[i]; ++i)
            if (field[i] >= 32 && field[i] < 127) s += field[i];
        return s.empty() ? kNoName : s;
    }

    size_t Count(Kind kind) const {
        size_t n = 0;
        for (const auto& [id, c] : contacts) n += c.kind == kind;
        return n;
    }

    // What a button does: the verb of a command, on a player picked from the
    // list rather than named. `add` is a request, or the answer to one.
    Command Act(const std::string& verb, const Id& id, int64_t now) {
        Command out;
        if (verb == "add")
            AddPlayer(id, now, out);
        else
            WithId(verb, id, NickOf(id), now, out);
        return out;
    }

    // ---- disk ----

    void Load(const std::filesystem::path& file) {
        std::ifstream in(file);
        std::string line;
        if (!in || !std::getline(in, line)) return;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line != "friends 1") return;
        for (int n = 0; n < 2000 && std::getline(in, line); ++n) {
            std::istringstream s(line);
            std::string tag, hex, nick;
            s >> tag;
            Id id{};
            if (tag == "set") {
                int v = 0, p = 0, inbox = 1, code = 1, seen = 0;
                uint32_t epoch = 0;
                if (s >> v >> p >> inbox >> code >> seen >> epoch && v >= 0 && v <= 2 && p >= 0 && p <= 2) {
                    visibility = static_cast<Visibility>(v);
                    policy = static_cast<JoinPolicy>(p);
                    inbox_open = inbox != 0;
                    code_enabled = code != 0;
                    show_last_seen = seen != 0;
                    code_epoch = epoch;
                    int presence = 1;
                    if (s >> presence) show_presence = presence != 0;
                    int only = 0, name = 1;
                    if (s >> only >> name) code_only = only != 0, by_name = name != 0;
                }
            } else if (tag == "c") {
                int kind = 0, fav = 0;
                Contact c;
                if (!(s >> kind >> hex >> fav >> c.since >> c.last_seen) || kind < 1 || kind > 4 ||
                    !FromHexId(hex, id)) {
                    continue;
                }
                std::getline(s >> std::ws, nick);
                c.kind = static_cast<Kind>(kind);
                c.favorite = fav != 0;
                c.nick = Clean(nick.c_str(), nick.size());
                contacts[id] = c;
            } else if (tag == "about" || tag == "fav") {
                std::getline(s >> std::ws, nick);
                if (tag == "about")
                    about = CleanText(nick, kAboutSize - 1);
                else
                    favorite_car = CleanText(nick, kCarSize - 1);
            } else if (tag == "via") {
                std::string code;
                s >> code >> hex;
                code = CleanCode(code);
                const auto c = FromHexId(hex, id) ? contacts.find(id) : contacts.end();
                if (!code.empty() && c != contacts.end() && c->second.kind == Kind::kPendingOut) c->second.via = code;
            } else if (tag == "onsite") {
                s >> hex;
                const auto c = FromHexId(hex, id) ? contacts.find(id) : contacts.end();
                if (c != contacts.end() && c->second.kind == Kind::kFriend) c->second.on_site = true;
            } else if (tag == "site") {
                int share = 0, start = 0, stop = 0;
                int64_t done = 0;
                if (s >> share >> start >> stop >> done && done >= 0) {
                    share_site = share != 0;
                    site_start = start != 0;
                    site_stop = stop != 0;
                    site_done = done;
                }
            } else if (tag == "nopics") {
                show_pictures = false;
            } else if (tag == "code") {
                s >> hex;
                const std::string code = CleanCode(hex);
                if (!code.empty() && codes.size() < kMaxPendingCodes) codes.insert(code);
            } else if (tag == "r" || tag == "g") {
                Recent r;
                if (!(s >> hex >> r.when) || !FromHexId(hex, id)) continue;
                std::getline(s >> std::ws, nick);
                r.nick = Clean(nick.c_str(), nick.size());
                r.guest = tag == "g";
                if (recents.size() < kMaxRecents) recents[id] = r;
            }
        }
        // A list saved without some of its names: the recent players may still have them.
        for (auto& [who, c] : contacts) {
            const auto r = recents.find(who);
            if (c.nick == kNoName && r != recents.end() && r->second.nick != kNoName)
                c.nick = r->second.nick, dirty = true;
        }
    }

    // Written to a temporary file first, so a crash never leaves half a list.
    bool Save(const std::filesystem::path& file) {
        std::filesystem::path temp = file;
        temp += ".new";
        {
            std::ofstream out(temp, std::ios::trunc);
            if (!out) return false;
            out << "friends 1\nset " << int(visibility) << ' ' << int(policy) << ' ' << inbox_open << ' '
                << code_enabled << ' ' << show_last_seen << ' ' << code_epoch << ' ' << show_presence << ' ' << code_only
                << ' ' << by_name << '\n';
            out << "site " << share_site << ' ' << site_start << ' ' << site_stop << ' ' << site_done << '\n';
            if (!about.empty()) out << "about " << about << '\n';
            if (!favorite_car.empty()) out << "fav " << favorite_car << '\n';
            if (!show_pictures) out << "nopics\n";
            for (const auto& [id, c] : contacts)
                out << "c " << int(c.kind) << ' ' << Hex(id) << ' ' << c.favorite << ' ' << c.since << ' '
                    << c.last_seen << ' ' << c.nick << '\n';
            for (const auto& [id, c] : contacts)
                if (!c.via.empty()) out << "via " << c.via << ' ' << Hex(id) << '\n';
            for (const auto& [id, c] : contacts)
                if (c.on_site) out << "onsite " << Hex(id) << '\n';
            for (const auto& code : codes) out << "code " << code << '\n';
            for (const auto& [id, r] : recents) out << (r.guest ? "g " : "r ") << Hex(id) << ' ' << r.when << ' ' << r.nick << '\n';
            out.flush();
            if (!out) return false;
        }
        std::error_code ec;
        std::filesystem::rename(temp, file, ec);
        if (ec) return false;
        dirty = false;
        return true;
    }

    // ---- relay ----

    bool sync_now = true;
    bool can_move = false;  // this game can join a friend on the other official server

    bool CanUpload() const { return !sync_now && !waiting_; }

    bool CanRead(const Id& id) const {
        auto it = contacts.find(id);
        return it != contacts.end() && it->second.kind == Kind::kFriend && (Flags(id) & kMutual);
    }

    // The sync, as message bodies.
    std::vector<std::vector<uint8_t>> BuildSync(uint32_t seq) {
        if (sync_now || waiting_) waiting_ = seq;
        sync_now = false;
        std::vector<SyncEntry> all;
        auto add = [&](EntryKind kind, const void* data, size_t n) {
            SyncEntry e{};
            e.kind = static_cast<uint8_t>(kind);
            std::memcpy(e.id, data, n);
            all.push_back(e);
        };
        for (const auto& [id, c] : contacts) {
            if (c.kind == Kind::kFriend) add(EntryKind::kFriend, id.data(), kIdSize);
            if (c.kind == Kind::kPendingOut) add(EntryKind::kPendingOut, id.data(), kIdSize);
            if (c.kind == Kind::kBlocked) add(EntryKind::kBlocked, id.data(), kIdSize);
        }
        for (const auto& code : codes) add(EntryKind::kCode, code.data(), code.size());
        // Given again while the answer is out: the relay forgets who gave a code when it restarts.
        size_t sent_codes = codes.size();
        for (const auto& [id, c] : contacts)
            if (c.kind == Kind::kPendingOut && !c.via.empty() && sent_codes++ < kMaxPendingCodes)
                add(EntryKind::kCode, c.via.data(), c.via.size());
        const size_t parts =
            std::min(kMaxSyncParts, std::max<size_t>(1, (all.size() + kSyncPerPart - 1) / kSyncPerPart));
        std::vector<std::vector<uint8_t>> out;
        for (size_t part = 0; part < parts; ++part) {
            const size_t first = part * kSyncPerPart;
            const size_t count = std::min(kSyncPerPart, all.size() - std::min(all.size(), first));
            SyncHead head{};
            head.seq = seq;
            head.part = static_cast<uint8_t>(part);
            head.parts = static_cast<uint8_t>(parts);
            head.visibility = static_cast<uint8_t>(visibility);
            head.policy = static_cast<uint8_t>(policy);
            head.flags = static_cast<uint8_t>((inbox_open ? 0 : kSyncInboxClosed) |
                                              (code_enabled ? kSyncCodeEnabled : 0) |
                                              (show_last_seen ? kSyncShowLastSeen : 0) |
                                              (show_presence ? 0 : kSyncHidePresence) |
                                              (code_only ? kSyncCodeOnly : 0) |
                                              (share_site ? kSyncOnSite : 0) |
                                              (can_move ? kSyncAcross : 0));
            if (show_presence) {
                head.activity = static_cast<uint8_t>(activity);
                std::memcpy(head.car, car.data(), std::min(car.size(), kCarSize - 1));
            }
            head.code_epoch = code_epoch;
            head.count = static_cast<uint8_t>(count);
            std::vector<uint8_t> body(sizeof(head) + count * sizeof(SyncEntry));
            std::memcpy(body.data(), &head, sizeof(head));
            if (count) std::memcpy(body.data() + sizeof(head), &all[first], count * sizeof(SyncEntry));
            out.push_back(std::move(body));
        }
        return out;
    }

    // Takes one part of the relay's state. When the answer is complete it
    // replaces `live` and returns what is new.
    std::vector<Event> TakeState(const uint8_t* body, size_t len, int64_t now) {
        StateHead head{};
        if (len < sizeof(head)) return {};
        std::memcpy(&head, body, sizeof(head));
        if (head.status != kStateOk || !head.parts || head.part >= head.parts || head.count > kStatePerPart ||
            len != sizeof(head) + head.count * sizeof(StateEntry)) {
            return {};
        }
        if (head.seq != state_seq_ || parts_.size() != head.parts) {
            state_seq_ = head.seq;
            parts_.assign(head.parts, std::nullopt);
        }
        std::vector<StateEntry> entries(head.count);
        if (head.count) std::memcpy(entries.data(), body + sizeof(head), head.count * sizeof(StateEntry));
        parts_[head.part] = std::move(entries);
        for (const auto& part : parts_)
            if (!part) return {};

        my_code = CleanCode({head.code, strnlen(head.code, kCodeSize)});
        std::vector<Event> events;
        std::map<Id, Live> next;
        for (const auto& part : parts_) {
            for (const StateEntry& e : *part) {
                Id id;
                std::memcpy(id.data(), e.id, kIdSize);
                const std::string nick = Clean(e.nick, kNickSize);
                if (e.flags & kGuest) {
                    Met(id, nick, now, true);
                    continue;
                }
                if (e.flags & kFromCode) {
                    // Only for a code this list is waiting on.
                    const std::string code = CleanCode({e.code, strnlen(e.code, kCodeSize)});
                    if (!codes.erase(code)) continue;
                    if (!contacts.count(id) && Count(Kind::kPendingOut) < kMaxPendingOut)
                        contacts[id] = {Kind::kPendingOut, nick, false, now, 0, code};
                    dirty = true;
                    continue;
                }
                auto c = contacts.find(id);
                if (c != contacts.end() && c->second.kind == Kind::kBlocked) continue;
                Live& l = next[id];
                l.nick = nick;
                if (c != contacts.end() && c->second.nick == kNoName && nick != kNoName)
                    c->second.nick = nick, dirty = true;
                l.flags |= e.flags;
                l.activity = static_cast<Activity>(e.activity <= 4 ? e.activity : 0);
                l.car.clear();
                for (size_t i = 0; i + 1 < kCarSize && e.car[i]; ++i)
                    if (e.car[i] >= 32 && e.car[i] < 127) l.car += e.car[i];
                const uint16_t before = live.count(id) ? live.at(id).flags : 0;
                if ((e.flags & kMutual) && c != contacts.end()) {
                    if (c->second.kind == Kind::kPendingOut) {
                        c->second.kind = Kind::kFriend;
                        c->second.since = now;
                        c->second.via.clear();
                        dirty = true;
                        events.push_back({Event::Type::kAccepted, nick});
                    } else if (c->second.kind == Kind::kFriend && !(before & kOnline)) {
                        events.push_back({Event::Type::kOnline, nick});
                    }
                    if (c->second.nick != nick) c->second.nick = nick, dirty = true;
                    if ((e.flags & kShowLastSeen) && now - c->second.last_seen >= 60)
                        c->second.last_seen = now, dirty = true;
                    if (!(e.flags & kShowLastSeen) && c->second.last_seen) c->second.last_seen = 0, dirty = true;
                    const bool on_site = (e.flags & kOnSite) != 0;
                    if (c->second.on_site != on_site) c->second.on_site = on_site, dirty = true;
                }
                const bool declined = c != contacts.end() && c->second.kind == Kind::kDeclined;
                if ((e.flags & kIncoming) && !(before & kIncoming) && !declined)
                    events.push_back({Event::Type::kRequest, nick});
                if ((e.flags & kInvited) && !(before & kInvited)) events.push_back({Event::Type::kInvite, nick});
                if (e.flags & kInMyRoom) Met(id, nick, now);
            }
        }
        if (waiting_ == head.seq) waiting_.reset();
        live = std::move(next);
        parts_.clear();
        return events;
    }

    // ---- what the player does ----

    // "verb [who]". `who` is a gamertag, or a friend code for add.
    Command Run(const std::string& line, int64_t now) {
        std::istringstream in(line);
        std::string verb, who;
        in >> verb;
        std::getline(in >> std::ws, who);
        while (!who.empty() && (who.back() == ' ' || who.back() == '\r')) who.pop_back();
        Command out;
        if (verb == "list") {
            out.reply = Describe(now);
        } else if (verb == "add") {
            Add(who, now, out);
        } else if (verb == "newcode") {
            NewCode();
            out.reply = "A new friend code comes with the next answer; the old one is dead.";
        } else if (verb == "add_policy" && SetAddPolicy(who)) {
            Set(out, verb, who);
        } else if (verb == "share" && (who == "on" || who == "off")) {
            share_site = site_start = who == "on";
            site_stop = !share_site;
            dirty = sync_now = true;
            Set(out, verb, who);
        } else if (verb == "visibility" && (who == "online" || who == "offline" || who == "session")) {
            sync_now = true;
            visibility = who == "online"    ? Visibility::kOnline
                         : who == "offline" ? Visibility::kOffline
                                            : Visibility::kSessionOnly;
            Set(out, verb, who);
        } else if (verb == "join_policy" && (who == "friends" || who == "invite" || who == "nobody")) {
            policy = who == "friends" ? JoinPolicy::kFriends
                     : who == "invite" ? JoinPolicy::kInviteOnly
                                       : JoinPolicy::kNobody;
            Set(out, verb, who);
        } else if ((verb == "requests" || verb == "codes" || verb == "lastseen" || verb == "presence") &&
                   (who == "on" || who == "off")) {
            (verb == "requests"   ? inbox_open
             : verb == "codes"    ? code_enabled
             : verb == "presence" ? show_presence
                                  : show_last_seen) = who == "on";
            Set(out, verb, who);
        } else {
            WithPlayer(verb, who, now, out);
        }
        return out;
    }

    // Who may ask to be a friend, from open to closed: "name" (also by name on the website), "met" (players
    // of the same session, or by code), "code", "nobody".
    const char* AddPolicy() const {
        return !inbox_open ? "nobody" : code_only ? "code" : by_name ? "name" : "met";
    }
    bool SetAddPolicy(const std::string& to) {
        if (to != "name" && to != "met" && to != "code" && to != "nobody") return false;
        inbox_open = to != "nobody";
        if (inbox_open) {
            const bool only = to == "code";
            // The code others may already hold, or have worked out, stops here.
            if (only && !code_only) NewCode();
            if (only) code_enabled = true;
            code_only = only;
            by_name = to == "name";
        }
        sync_now = dirty = true;
        return true;
    }

    // ---- what the website asks for ----

    // One change the player made on the website; `did` is what to tell him, empty when nothing changed. Only
    // these verbs, and each only on a contact it fits: the website is not trusted with more (site_friends_core.h).
    void TakeWish(const std::string& verb, const std::string& target, const std::string& value, int64_t now,
                  std::string& did) {
        did.clear();
        if (verb == "set") {
            const std::string before = AddPolicy();
            Command c;
            if (target == "add" && value != before && SetAddPolicy(value))
                did = std::string("who can add you is now ") + AddPolicyText();
            else if (target == "see" && (value == "friends" || value == "session" || value == "nobody"))
                c = Run("visibility " + std::string(value == "friends" ? "online" : value == "nobody" ? "offline" : value), now);
            else if (target == "join" && (value == "friends" || value == "invite" || value == "nobody"))
                c = Run("join_policy " + value, now);
            else if ((target == "doing" || target == "seen") && (value == "0" || value == "1"))
                c = Run((target == "doing" ? "presence " : "lastseen ") + std::string(value == "1" ? "on" : "off"), now);
            if (!c.reply.empty()) did = "your friend settings changed", dirty = sync_now = true;
            return;
        }
        if (verb == "newcode") {
            NewCode();
            did = "you have a new friend code";
            return;
        }
        if (verb == "addcode") {
            const std::string code = CleanCode(target);
            if (code.empty() || code == my_code || codes.count(code) || codes.size() >= kMaxPendingCodes) return;
            codes.insert(code);
            sync_now = dirty = true;
            did = "friend request with a code";
            return;
        }
        Id id;
        if (!FromHexId(target, id) || id == self) return;
        const auto c = contacts.find(id);
        const std::optional<Kind> kind = c == contacts.end() ? std::nullopt : std::optional<Kind>(c->second.kind);
        const std::string known = NickOf(id);
        const std::string nick = known == kNoName ? Clean(value.data(), value.size()) : known;
        if ((verb == "add" || verb == "accept") && (!kind || *kind == Kind::kDeclined)) {
            Command out;
            AddPlayer(id, now, out);
            const auto made = contacts.find(id);
            if (made == contacts.end() || made->second.kind == Kind::kDeclined) return;
            if (made->second.nick == kNoName) made->second.nick = nick;
            did = made->second.kind == Kind::kFriend ? nick + " is now a friend" : "friend request to " + nick;
        } else if (verb == "decline" && !kind) {
            if (Count(Kind::kDeclined) >= kMaxDeclined) return;
            Put(id, Kind::kDeclined, now);
            did = "request of " + nick + " declined";
        } else if (verb == "remove" && (kind == Kind::kFriend || kind == Kind::kPendingOut)) {
            Command out;
            WithId(verb, id, nick, now, out);
            did = kind == Kind::kFriend ? nick + " removed" : "request to " + nick + " cancelled";
        } else if (verb == "block" && kind != Kind::kBlocked && Count(Kind::kBlocked) < kMaxBlocked) {
            Command out;
            WithId(verb, id, nick, now, out);
            if (contacts[id].nick == kNoName) contacts[id].nick = nick;
            did = nick + " blocked";
        } else if (verb == "unblock" && kind == Kind::kBlocked) {
            contacts.erase(id);
            did = nick + " unblocked";
        } else if ((verb == "fav" || verb == "unfav") && kind == Kind::kFriend &&
                   c->second.favorite != (verb == "fav")) {
            c->second.favorite = verb == "fav";
            did = nick + (c->second.favorite ? " is a favorite" : " is not a favorite any more");
        }
        if (!did.empty()) sync_now = dirty = true;
    }
    static constexpr size_t kMaxDeclined = 200;  // by the website: the file holds 2000 lines
    Id self{};                                   // this player's own id

    const char* AddPolicyText() const {
        return !inbox_open ? "Nobody" : code_only ? "Only my friend code" : by_name ? "Anyone" : "Players I meet, or my code";
    }

    static const char* ActivityText(Activity a) {
        switch (a) {
            case Activity::kFreeRoam: return "free roam";
            case Activity::kRace: return "racing";
            case Activity::kGarage: return "in the garage";
            case Activity::kMenu: return "in menus";
            default: return "";
        }
    }

    std::string Describe(int64_t now) const {
        std::ostringstream out;
        out << "my code: " << (code_enabled ? (my_code.empty() ? "(not connected)" : my_code) : "(off)") << '\n';
        std::vector<std::pair<Id, const Contact*>> friends;
        for (const auto& [id, c] : contacts)
            if (c.kind == Kind::kFriend) friends.push_back({id, &c});
        std::sort(friends.begin(), friends.end(), [](const auto& a, const auto& b) {
            if (a.second->favorite != b.second->favorite) return a.second->favorite;
            return a.second->nick < b.second->nick;
        });
        for (const auto& [id, c] : friends) {
            const uint16_t f = Flags(id);
            out << (c->favorite ? "* " : "  ") << c->nick;
            if (f & kOnline) {
                const Live& l = live.at(id);
                out << "  online";
                if (l.activity != Activity::kUnknown) out << ", " << ActivityText(l.activity);
                if (!l.car.empty()) out << ", " << l.car;
                if (f & kRoomOpen) out << ", can join";
                if (f & kInvited) out << ", INVITES YOU";
            } else if (c->last_seen) {
                out << "  offline, last seen " << (now - c->last_seen) / 3600 << " h ago";
            } else {
                out << "  offline";
            }
            out << '\n';
        }
        for (const auto& [id, l] : live) {
            const auto c = contacts.find(id);
            if ((l.flags & kIncoming) && c == contacts.end()) out << "request from: " << l.nick << '\n';
        }
        for (const auto& [id, c] : contacts) {
            if (c.kind == Kind::kPendingOut) out << "asked: " << c.nick << '\n';
            if (c.kind == Kind::kBlocked) out << "blocked: " << c.nick << '\n';
        }
        for (const auto& code : codes) out << "looking for code: " << code << '\n';
        for (const auto& [id, r] : recents)
            if (!contacts.count(id)) out << "recent: " << r.nick << (r.guest ? " (guest)" : "") << '\n';
        return out.str();
    }

 private:
    // A random epoch: the next number could be worked out by who knows the id.
    void NewCode() {
        const uint32_t old = code_epoch;
        std::random_device random;
        while (code_epoch == old) code_epoch = random();
        sync_now = dirty = true;
    }
    static bool SameNick(const std::string& a, const std::string& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   auto low = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
                   return low(x) == low(y);
               });
    }
    uint16_t Flags(const Id& id) const {
        const auto it = live.find(id);
        return it == live.end() ? 0 : it->second.flags;
    }
    static void Set(Command& out, const std::string& verb, const std::string& value) {
        out.reply = verb + " = " + value;
    }
    void Met(const Id& id, const std::string& nick, int64_t now, bool guest = false) {
        const auto it = recents.find(id);
        if (it != recents.end() && now - it->second.when < 600) return;
        recents[id] = {nick, now, guest};
        for (auto r = recents.begin(); r != recents.end();)
            r = now - r->second.when > kRecentSeconds ? recents.erase(r) : std::next(r);
        while (recents.size() > kMaxRecents) {
            auto oldest = std::min_element(recents.begin(), recents.end(),
                                           [](const auto& a, const auto& b) { return a.second.when < b.second.when; });
            recents.erase(oldest);
        }
        dirty = true;
    }
    // Every player this list knows by that name. Two keys under one name is
    // possible over time (a nick can change hands), so none is picked then.
    std::optional<Id> Find(const std::string& nick, Command& out) const {
        std::set<Id> hits;
        for (const auto& [id, c] : contacts)
            if (SameNick(c.nick, nick)) hits.insert(id);
        for (const auto& [id, l] : live)
            if (SameNick(l.nick, nick)) hits.insert(id);
        if (hits.empty())
            for (const auto& [id, r] : recents)
                if (SameNick(r.nick, nick)) hits.insert(id);
        if (hits.size() == 1) return *hits.begin();
        out.reply = hits.empty() ? "Nobody here goes by " + nick : "More than one player goes by " + nick;
        return std::nullopt;
    }
    std::string NickOf(const Id& id) const {
        if (live.count(id)) return live.at(id).nick;
        if (contacts.count(id)) return contacts.at(id).nick;
        return recents.count(id) ? recents.at(id).nick : kNoName;
    }
    void Put(const Id& id, Kind kind, int64_t now) {
        // Looked up before the contact exists: a new one, still without a name, would answer for itself.
        const std::string nick = NickOf(id);
        Contact& c = contacts[id];
        if (c.nick.empty()) c.nick = nick;
        c.kind = kind;
        c.since = now;
        if (kind != Kind::kPendingOut) c.via.clear();
        dirty = true;
    }

    void Add(const std::string& who, int64_t now, Command& out) {
        const std::string code = CleanCode(who);
        if (!code.empty()) {
            if (code == my_code) {
                out.reply = "That is your own code.";
            } else if (codes.size() >= kMaxPendingCodes) {
                out.reply = "Too many codes waiting.";
            } else {
                codes.insert(code);
                dirty = true;
                out.reply = "Code kept: the request goes when its owner is online.";
            }
            return;
        }
        const auto id = Find(who, out);
        if (id) AddPlayer(*id, now, out);
    }
    void AddPlayer(const Id& id, int64_t now, Command& out) {
        const auto c = contacts.find(id);
        if (recents.count(id) && recents.at(id).guest) {
            out.reply = "A guest has no identity and cannot be added.";
        } else if (c != contacts.end() && c->second.kind == Kind::kFriend) {
            out.reply = "Already a friend.";
        } else if (Flags(id) & kIncoming) {
            Accept(id, now, out);
        } else if (Count(Kind::kPendingOut) >= kMaxPendingOut || Count(Kind::kFriend) >= kMaxFriends) {
            out.reply = "The list is full.";
        } else {
            Put(id, Kind::kPendingOut, now);
            out.reply = "Request sent to " + NickOf(id);
        }
    }
    void Accept(const Id& id, int64_t now, Command& out) {
        if (Count(Kind::kFriend) >= kMaxFriends) {
            out.reply = "The list is full.";
            return;
        }
        Put(id, Kind::kFriend, now);
        out.reply = NickOf(id) + " is now a friend.";
    }

    void WithPlayer(const std::string& verb, const std::string& who, int64_t now, Command& out) {
        static const std::set<std::string> kVerbs = {"accept", "decline", "remove", "block", "unblock",
                                                     "favorite", "invite",  "join",  "dismiss"};
        if (!kVerbs.count(verb) || who.empty()) {
            out.reply =
                "Commands: list, add <code|name>, accept, decline, remove, block, unblock, favorite, invite, join, "
                "dismiss <name>, newcode, visibility online|offline|session, join_policy friends|invite|nobody, "
                "add_policy name|met|code|nobody, requests|codes|lastseen|share on|off";
            return;
        }
        const auto id = Find(who, out);
        if (id) WithId(verb, *id, who, now, out);
    }
    void WithId(const std::string& verb, const Id& id, const std::string& who, int64_t now, Command& out) {
        const auto c = contacts.find(id);
        const bool is_friend = c != contacts.end() && c->second.kind == Kind::kFriend;
        if (verb == "accept") {
            if (Flags(id) & kIncoming)
                Accept(id, now, out);
            else
                out.reply = "No request from " + who;
        } else if (verb == "decline") {
            Put(id, Kind::kDeclined, now);
            out.reply = "Request declined.";
        } else if (verb == "remove") {
            contacts.erase(id);
            live.erase(id);
            sync_now = dirty = true;
            out.reply = "Removed.";
        } else if (verb == "block") {
            if (Count(Kind::kBlocked) >= kMaxBlocked) {
                out.reply = "The block list is full.";
                return;
            }
            sync_now = true;
            Put(id, Kind::kBlocked, now);
            live.erase(id);
            out.reply = "Blocked.";
        } else if (verb == "unblock") {
            if (c != contacts.end() && c->second.kind == Kind::kBlocked) contacts.erase(c), dirty = true;
            out.reply = "Unblocked.";
        } else if (verb == "favorite") {
            if (!is_friend) {
                out.reply = "Not a friend.";
                return;
            }
            c->second.favorite = !c->second.favorite;
            dirty = true;
            out.reply = c->second.favorite ? "Favorite." : "Not a favorite.";
        } else if (!is_friend) {
            out.reply = "Not a friend.";
        } else {
            out.op = verb == "invite" ? Op::kInvite : verb == "join" ? Op::kJoin : Op::kDismiss;
            out.target = id;
            out.reply = verb + ": sent.";
        }
    }

    uint32_t state_seq_ = 0;
    std::optional<uint32_t> waiting_;
    std::vector<std::optional<std::vector<StateEntry>>> parts_;
};

}  // namespace larecomp::friends

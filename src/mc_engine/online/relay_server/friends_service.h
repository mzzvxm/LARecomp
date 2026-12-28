// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The relay's side of friends (../protocol/friends_protocol.h). Memory only,
// nothing on disk, and no sockets: relay_server.cpp says who is connected and
// sends what comes out. Relay thread only.
//
// Rules:
//   - everything between two players needs both lists: A has B and B has A,
//     both connected, neither blocking the other;
//   - a refusal looks like a success (invite) or gives no reason (join);
//   - limits are per identity key, so reconnecting does not reset them;
//   - who takes requests by friend code only hears of nobody who did not give it;
//   - who shares with the website is told only to friends who do too.
//

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../protocol/friends_protocol.h"
#include "../online_version.h"

namespace larecomp::friends {

using Id = std::array<uint8_t, kIdSize>;

// One connected player with a proven key.
struct Member {
    Id id{};
    std::string nick;
    uint32_t room = 0;           // players with the same number trade game data
    uint32_t host_vip = 0;       // the session's host, 0 = not in a session
    bool room_full = false;
    bool guest = false;          // no proven key: only shown to who shares its room
    std::vector<browser::Prop> props;  // of the host's session
    // Which relay the player is on: 0 this one, else one linked to it. Rooms and hosts are numbered by their
    // own relay, so only players of one relay can share a room, invite or join.
    uint8_t relay = 0;
};

class Service {
 public:
    static constexpr size_t kMaxPlayers = 4096;
    static constexpr int kSyncsPerMinute = 30;
    static constexpr int kRequestsPerHour = 10;
    static constexpr int kRequestsPerDay = 30;
    static constexpr int kInvitesPerHour = 20;
    static constexpr int kInvitesPerTargetPerMinute = 3;
    static constexpr int kJoinsPerHour = 30;
    static constexpr int kCodesPerHour = 10;  // different codes tried
    static constexpr int kProfilesPerMinute = 30;
    static constexpr int kPicturesPerMinute = 30;

    // One sync part. True when it completed a sync: then State() answers it.
    bool Sync(const Id& id, const uint8_t* body, size_t len, int64_t now) {
        SyncHead head{};
        if (len < sizeof(head)) return false;
        std::memcpy(&head, body, sizeof(head));
        if (!head.parts || head.parts > kMaxSyncParts || head.part >= head.parts || head.count > kSyncPerPart ||
            len != sizeof(head) + head.count * sizeof(SyncEntry) || head.visibility > 2 || head.policy > 2) {
            return false;
        }
        if (!players_.count(id) && players_.size() >= kMaxPlayers) return false;
        // A sync already applied, or an older one, sent again by someone else.
        if (head.seq <= Of(id, now).last_sync) return false;
        Player& p = players_[id];
        p.seen = now;
        if (p.building_seq != head.seq || p.parts.size() != head.parts) {
            // A new sync starts; count it here so half syncs are limited too.
            if (!Spend(id, kWindowSync, kSyncsPerMinute, 60000, now)) return false;
            p.building_seq = head.seq;
            p.parts.assign(head.parts, {});
            p.have = 0;
        }
        std::vector<SyncEntry>& part = p.parts[head.part];
        if (part.empty()) {
            part.resize(head.count + 1);  // one spare marks "received" for an empty part
            if (head.count) std::memcpy(part.data(), body + sizeof(head), head.count * sizeof(SyncEntry));
            ++p.have;
        }
        if (p.have != head.parts) return false;
        Apply(id, p, head, now);
        p.parts.clear();
        p.building_seq = 0;
        return true;
    }

    // What `id` may know now, as message bodies.
    std::vector<std::vector<uint8_t>> State(const Id& id, const std::vector<Member>& online, int64_t now) {
        std::vector<StateEntry> out;
        auto self = players_.find(id);
        const Member* me = Find(online, id);
        if (self == players_.end() || !me) return {};
        Player& p = self->second;
        std::set<Id> done;
        auto add = [&](const Member& m, uint16_t flags, const std::string& code, const Player* shows = nullptr) {
            StateEntry e{};
            if (shows) {
                e.activity = shows->activity;
                std::memcpy(e.car, shows->car, kCarSize);
            }
            std::memcpy(e.id, m.id.data(), kIdSize);
            std::memcpy(e.nick, m.nick.data(), std::min(m.nick.size(), kNickSize - 1));
            std::memcpy(e.code, code.data(), std::min(code.size(), kCodeChars));
            e.flags = flags;
            out.push_back(e);
        };

        // Codes this player is waiting on, turned into ids.
        for (const std::string& code : p.codes) {
            for (const Member& m : online) {
                auto it = players_.find(m.id);
                if (m.id == id || it == players_.end() || !it->second.code_enabled ||
                    CodeFor(m.id.data(), it->second.code_epoch) != code) {
                    continue;
                }
                // Blocked, hidden or closed: the code just does not resolve.
                if (!it->second.blocked.count(id) && it->second.visibility != Visibility::kOffline &&
                    it->second.inbox_open) {
                    add(m, kFromCode, code);
                }
                break;
            }
        }

        for (const Member& m : online) {
            if (m.guest) {
                if (SharesRoom(m, *me)) add(m, kInMyRoom | kGuest, {});
                continue;
            }
            if (m.id == id || done.count(m.id) || p.blocked.count(m.id)) continue;
            auto it = players_.find(m.id);
            if (it == players_.end()) continue;
            const Player& other = it->second;
            if (other.blocked.count(id)) continue;
            const bool mutual = p.friends.count(m.id) && other.friends.count(id);
            uint16_t flags = 0;
            const Player* shows = nullptr;
            if (mutual) {
                // A hidden friend is left out, the same as one who is away.
                if (Visible(other, m)) {
                    flags |= kMutual | kOnline;
                    if (other.show_presence) shows = &other;
                    if (other.show_last_seen) flags |= kShowLastSeen;
                    if (p.on_site && other.on_site) flags |= kOnSite;
                    // Across two relays only a game that says it can move there hears of a session.
                    const bool elsewhere = m.relay != me->relay;
                    if (elsewhere && p.across) flags |= kElsewhere;
                    const bool invited = (!elsewhere || p.across) && Invited(m.id, id, m, now);
                    if (invited) flags |= kInvited;
                    if (CanJoin(other, m, *me, invited, p.across)) flags |= kRoomOpen;
                }
            } else if (p.incoming.count(m.id) && other.outgoing.count(id)) {
                flags |= kIncoming;
            }
            if (SharesRoom(m, *me) && other.visibility != Visibility::kOffline && other.inbox_open &&
                (!other.code_only || mutual)) {
                flags |= kInMyRoom;
            }
            if (!flags) continue;
            done.insert(m.id);
            add(m, flags, {}, shows);
        }

        const size_t parts = std::max<size_t>(1, (out.size() + kStatePerPart - 1) / kStatePerPart);
        std::vector<std::vector<uint8_t>> bodies;
        const std::string code = p.code_enabled ? CodeFor(id.data(), p.code_epoch) : std::string();
        for (size_t part = 0; part < parts && part < 255; ++part) {
            const size_t first = part * kStatePerPart;
            const size_t count = std::min(kStatePerPart, out.size() - std::min(out.size(), first));
            StateHead head{};
            head.seq = p.seq;
            head.part = static_cast<uint8_t>(part);
            head.parts = static_cast<uint8_t>(std::min<size_t>(parts, 255));
            head.status = kStateOk;
            head.count = static_cast<uint8_t>(count);
            std::memcpy(head.code, code.data(), code.size());
            std::memcpy(head.self, id.data(), kIdSize);
            std::vector<uint8_t> body(sizeof(head) + count * sizeof(StateEntry));
            std::memcpy(body.data(), &head, sizeof(head));
            if (count) std::memcpy(body.data() + sizeof(head), &out[first], count * sizeof(StateEntry));
            bodies.push_back(std::move(body));
        }
        return bodies;
    }

    // False when the message is unusable (no reply at all).
    bool Action(const Id& id, const uint8_t* body, size_t len, const std::vector<Member>& online, int64_t now,
                ReplyBody& reply) {
        ActionBody a{};
        if (len != sizeof(a)) return false;
        std::memcpy(&a, body, sizeof(a));
        auto self = players_.find(id);
        const Member* me = Find(online, id);
        if (self == players_.end() || !me) return false;
        reply = {};
        reply.seq = a.seq;
        reply.op = a.op;
        std::memcpy(reply.id, a.id, kIdSize);
        Id target;
        std::memcpy(target.data(), a.id, kIdSize);

        // An older action, or one from before a reconnect, sent again.
        Limits& limits = Of(id, now);
        if (a.seq < limits.last_action) return false;
        // A resend of the last action gets the same answer and costs nothing.
        Player& p = self->second;
        if (p.last_action == a.seq && p.last_reply.op == a.op && !std::memcmp(p.last_reply.id, a.id, kIdSize)) {
            reply = p.last_reply;
            return true;
        }
        if (a.seq == limits.last_action) return false;

        const Member* m = Find(online, target);
        auto it = players_.find(target);
        const bool mutual = m && it != players_.end() && p.friends.count(target) && it->second.friends.count(id) &&
                            !p.blocked.count(target) && !it->second.blocked.count(id);
        switch (static_cast<Op>(a.op)) {
            case Op::kInvite:
                reply.ok = 1;
                if (mutual && me->host_vip && (m->relay == me->relay || it->second.across) &&
                    p.visibility != Visibility::kOffline &&
                    it->second.visibility != Visibility::kOffline &&
                    Spend(id, kWindowInvite, kInvitesPerHour, 3600000, now) &&
                    SpendTarget(id, target, kInvitesPerTargetPerMinute, now)) {
                    invites_[{id, target}] = {now + kInviteLifeMs, me->host_vip};
                }
                break;
            case Op::kJoin:
                if (mutual && Spend(id, kWindowJoin, kJoinsPerHour, 3600000, now) && Visible(it->second, *m) &&
                    // The room is joined on its own relay: whoever is on the other one moves there first.
                    CanJoin(it->second, *m, *me, Invited(target, id, *m, now), false)) {
                    reply.ok = 1;
                    reply.host_vip = m->host_vip;
                    for (const auto& p : m->props) {
                        if (reply.prop_count >= browser::kRoomProps) break;
                        if (larecomp::online_version::IsReservedProp(p.id)) continue;
                        reply.props[reply.prop_count++] = p;
                    }
                    invites_.erase({target, id});
                }
                break;
            case Op::kDismiss:
                reply.ok = 1;
                invites_.erase({target, id});
                break;
            default:
                return false;
        }
        p.last_action = a.seq;
        limits.last_action = a.seq;
        p.last_reply = reply;
        return true;
    }

    // The player's own card. Taken only from who has synced, newest first.
    bool SetProfile(const Id& id, const uint8_t* body, size_t len) {
        ProfileBody in{};
        auto self = players_.find(id);
        if (len != sizeof(in) || self == players_.end()) return false;
        std::memcpy(&in, body, sizeof(in));
        Player& p = self->second;
        if (in.seq < p.profile_seq) return false;
        p.profile_seq = in.seq;
        p.about = CleanText({in.about, kAboutSize}, kAboutSize - 1);
        p.favorite_car = CleanText({in.car, kCarSize}, kCarSize - 1);
        return true;
    }

    // One part of the player's picture. It shows once every part is in and the
    // whole matches its hash.
    bool SetPicture(const Id& id, const uint8_t* body, size_t len) {
        PictureSet in{};
        auto self = players_.find(id);
        if (len != sizeof(in) || self == players_.end()) return false;
        std::memcpy(&in, body, sizeof(in));
        Player& p = self->second;
        if (!in.parts) {
            p.picture.clear();
            p.staging.clear();
            p.picture_hash = p.staging_hash = 0;
            return true;
        }
        if (in.parts != kPictureParts || in.part >= kPictureParts || !in.hash) return false;
        if (in.hash == p.picture_hash) return true;
        if (in.hash != p.staging_hash) {
            p.staging.assign(kPictureBytes, 0);
            p.staging_hash = in.hash;
            p.staging_mask = 0;
        }
        std::memcpy(p.staging.data() + in.part * kPictureChunk, in.data, kPictureChunk);
        p.staging_mask |= 1u << in.part;
        if (p.staging_mask != (1u << kPictureParts) - 1) return true;
        if (PictureHash(p.staging.data(), p.staging.size()) == in.hash) {
            p.picture = std::move(p.staging);
            p.picture_hash = in.hash;
        }
        p.staging.clear();
        p.staging_hash = 0;
        return true;
    }

    // A picture asked for, under the same rule as the card. Nothing comes back
    // for one the asker already holds, or for who may not see it.
    std::vector<PictureData> Picture(const Id& id, const uint8_t* body, size_t len, const std::vector<Member>& online,
                                     int64_t now) {
        std::vector<PictureData> out;
        PictureGet in{};
        auto self = players_.find(id);
        if (len != sizeof(in) || self == players_.end() || !Find(online, id)) return out;
        std::memcpy(&in, body, sizeof(in));
        if (!Spend(id, kWindowPicture, kPicturesPerMinute, 60000, now)) return out;
        Id target;
        std::memcpy(target.data(), in.id, kIdSize);
        const Member* m = Find(online, target);
        const auto it = players_.find(target);
        if (!m || it == players_.end()) return out;
        const Player& p = self->second;
        const Player& other = it->second;
        const bool mutual = p.friends.count(target) && other.friends.count(id) && !p.blocked.count(target) &&
                            !other.blocked.count(id);
        if (target != id && !(mutual && Visible(other, *m))) return out;
        if (other.picture_hash == in.have) return out;
        const uint16_t parts = other.picture_hash ? kPictureParts : 0;
        for (uint16_t i = 0; i < std::max<uint16_t>(parts, 1); ++i) {
            PictureData d{};
            d.seq = in.seq;
            std::memcpy(d.id, in.id, kIdSize);
            d.hash = other.picture_hash;
            d.part = i;
            d.parts = parts;
            if (parts) std::memcpy(d.data, other.picture.data() + i * kPictureChunk, kPictureChunk);
            out.push_back(d);
        }
        return out;
    }

    // A card asked for: a mutual friend's, while it can be seen, or one's own.
    bool Profile(const Id& id, const uint8_t* body, size_t len, const std::vector<Member>& online, int64_t now,
                 ProfileData& out) {
        ProfileGetBody in{};
        auto self = players_.find(id);
        if (len != sizeof(in) || self == players_.end() || !Find(online, id)) return false;
        std::memcpy(&in, body, sizeof(in));
        if (!Spend(id, kWindowProfile, kProfilesPerMinute, 60000, now)) return false;
        out = {};
        out.seq = in.seq;
        std::memcpy(out.id, in.id, kIdSize);
        Id target;
        std::memcpy(target.data(), in.id, kIdSize);
        const Player& p = self->second;
        const Member* m = Find(online, target);
        const auto it = players_.find(target);
        if (!m || it == players_.end()) return true;
        const Player& other = it->second;
        const bool mutual = p.friends.count(target) && other.friends.count(id) && !p.blocked.count(target) &&
                            !other.blocked.count(id);
        if (target != id && !(mutual && Visible(other, *m))) return true;
        out.known = 1;
        std::memcpy(out.about, other.about.data(), std::min(other.about.size(), kAboutSize - 1));
        std::memcpy(out.car, other.favorite_car.data(), std::min(other.favorite_car.size(), kCarSize - 1));
        return true;
    }

    // The player is gone: its lists and its invites go with it. The limits stay.
    void Drop(const Id& id) {
        players_.erase(id);
        for (auto it = invites_.begin(); it != invites_.end();) {
            if (it->first.first == id || it->first.second == id)
                it = invites_.erase(it);
            else
                ++it;
        }
    }

    // Forgets who stopped syncing and the limits that ran out.
    void Sweep(int64_t now) {
        std::vector<Id> gone;
        for (const auto& [id, p] : players_)
            if (now - p.seen > kStateStaleMs) gone.push_back(id);
        for (const Id& id : gone) Drop(id);
        for (auto it = invites_.begin(); it != invites_.end();)
            it = it->second.until <= now ? invites_.erase(it) : std::next(it);
        for (auto it = limits_.begin(); it != limits_.end();)
            it = now - it->second.seen > 24 * 3600000ll ? limits_.erase(it) : std::next(it);
    }

 private:
    enum Window { kWindowSync, kWindowRequestHour, kWindowRequestDay, kWindowInvite, kWindowJoin, kWindowProfile, kWindowPicture, kWindowCount };

    struct Player {
        int64_t seen = 0;
        uint32_t seq = 0;
        Visibility visibility = Visibility::kOnline;
        JoinPolicy policy = JoinPolicy::kFriends;
        bool inbox_open = true, code_enabled = true, show_last_seen = false;
        uint32_t code_epoch = 0;
        bool show_presence = true;
        bool across = false;  // can move to the other relay to join
        bool code_only = false;
        bool on_site = false;
        uint8_t activity = 0;
        char car[kCarSize] = {};
        std::set<Id> friends, blocked;
        std::set<Id> outgoing;  // pending requests that passed the limits
        std::set<Id> incoming;
        std::set<std::string> codes;
        // A sync under way.
        uint32_t building_seq = 0;
        std::vector<std::vector<SyncEntry>> parts;
        size_t have = 0;
        uint32_t last_action = 0;
        ReplyBody last_reply{};
        uint32_t profile_seq = 0;
        std::string about, favorite_car;
        std::vector<uint8_t> picture, staging;
        uint32_t picture_hash = 0, staging_hash = 0, staging_mask = 0;
    };
    struct Count {
        int64_t since = 0;
        int n = 0;
    };
    struct Limits {
        int64_t seen = 0;
        std::array<Count, kWindowCount> windows{};
        std::map<Id, Count> per_target;
        std::map<Id, int64_t> asked;        // request targets, when first asked
        std::map<std::string, int64_t> codes;  // codes tried
        uint32_t last_sync = 0, last_action = 0;  // the newest seq taken
        std::map<Id, uint32_t> gave_code;  // whose code this player gave, and its epoch
    };
    struct Invite {
        int64_t until;
        uint32_t host_vip;
    };

    Limits& Of(const Id& id, int64_t now) {
        if (limits_.size() >= 4 * kMaxPlayers && !limits_.count(id)) limits_.clear();
        Limits& l = limits_[id];
        l.seen = now;
        return l;
    }
    static bool Take(Count& c, int limit, int64_t window, int64_t now) {
        if (!c.since || now - c.since >= window) c = {now, 0};
        if (c.n >= limit) return false;
        ++c.n;
        return true;
    }
    bool Spend(const Id& id, Window w, int limit, int64_t window, int64_t now) {
        return Take(Of(id, now).windows[w], limit, window, now);
    }
    bool SpendTarget(const Id& id, const Id& target, int limit, int64_t now) {
        Limits& l = Of(id, now);
        if (l.per_target.size() >= 256) l.per_target.clear();
        return Take(l.per_target[target], limit, 60000, now);
    }
    // A request already made today costs nothing again.
    bool MayRequest(const Id& id, const Id& target, int64_t now) {
        Limits& l = Of(id, now);
        for (auto it = l.asked.begin(); it != l.asked.end();)
            it = now - it->second > 24 * 3600000ll ? l.asked.erase(it) : std::next(it);
        if (l.asked.count(target)) return true;
        if (!Spend(id, kWindowRequestDay, kRequestsPerDay, 24 * 3600000ll, now) ||
            !Spend(id, kWindowRequestHour, kRequestsPerHour, 3600000, now)) {
            return false;
        }
        l.asked[target] = now;
        return true;
    }
    bool MayTryCode(const Id& id, const std::string& code, int64_t now) {
        Limits& l = Of(id, now);
        for (auto it = l.codes.begin(); it != l.codes.end();)
            it = now - it->second > 3600000 ? l.codes.erase(it) : std::next(it);
        if (l.codes.count(code)) return true;
        if (l.codes.size() >= kCodesPerHour) return false;
        l.codes[code] = now;
        return true;
    }

    static const Member* Find(const std::vector<Member>& online, const Id& id) {
        for (const Member& m : online)
            if (m.id == id) return &m;
        return nullptr;
    }
    static bool Visible(const Player& p, const Member& m) {
        return p.visibility == Visibility::kOnline || (p.visibility == Visibility::kSessionOnly && m.host_vip);
    }
    static bool SharesRoom(const Member& m, const Member& me) {
        return m.room && m.relay == me.relay && m.room == me.room;
    }
    // `across`: the other relay's sessions count too, for a player who can move there.
    static bool CanJoin(const Player& host, const Member& m, const Member& me, bool invited, bool across) {
        const bool elsewhere = m.relay != me.relay;
        if (!m.host_vip || m.room_full || (elsewhere && !across) || (!elsewhere && m.room == me.room)) return false;
        return host.policy == JoinPolicy::kFriends || (host.policy == JoinPolicy::kInviteOnly && invited);
    }
    // `from` invited `to` to the session it is still in.
    bool Invited(const Id& from, const Id& to, const Member& m, int64_t now) const {
        auto it = invites_.find({from, to});
        return it != invites_.end() && it->second.until > now && it->second.host_vip == m.host_vip;
    }

    void Apply(const Id& id, Player& p, const SyncHead& head, int64_t now) {
        p.seq = head.seq;
        p.visibility = static_cast<Visibility>(head.visibility);
        p.policy = static_cast<JoinPolicy>(head.policy);
        p.inbox_open = !(head.flags & kSyncInboxClosed);
        p.code_enabled = (head.flags & kSyncCodeEnabled) != 0;
        p.show_last_seen = (head.flags & kSyncShowLastSeen) != 0;
        p.code_epoch = head.code_epoch;
        p.show_presence = !(head.flags & kSyncHidePresence);
        p.across = (head.flags & kSyncAcross) != 0;
        p.code_only = (head.flags & kSyncCodeOnly) != 0;
        p.on_site = (head.flags & kSyncOnSite) != 0;
        p.activity = head.activity;
        std::memcpy(p.car, head.car, kCarSize);
        Of(id, now).last_sync = head.seq;

        std::set<Id> friends, blocked, wanted;
        std::set<std::string> codes;
        for (const auto& part : p.parts) {
            for (size_t i = 0; i + 1 < part.size(); ++i) {
                const SyncEntry& e = part[i];
                Id other;
                std::memcpy(other.data(), e.id, kIdSize);
                if (e.kind == static_cast<uint8_t>(EntryKind::kCode)) {
                    const char* text = reinterpret_cast<const char*>(e.id);
                    const std::string code = CleanCode({text, strnlen(text, kCodeSize)});
                    if (!code.empty() && codes.size() < kMaxPendingCodes && MayTryCode(id, code, now))
                        codes.insert(code);
                    continue;
                }
                if (other == id) continue;
                if (e.kind == static_cast<uint8_t>(EntryKind::kFriend) && friends.size() < kMaxFriends)
                    friends.insert(other);
                else if (e.kind == static_cast<uint8_t>(EntryKind::kPendingOut) && wanted.size() < kMaxPendingOut)
                    wanted.insert(other);
                else if (e.kind == static_cast<uint8_t>(EntryKind::kBlocked) && blocked.size() < kMaxBlocked)
                    blocked.insert(other);
            }
        }
        // A request is consent too: when the other side accepts, the two are
        // friends before this side has heard of it.
        friends.insert(wanted.begin(), wanted.end());
        p.friends = std::move(friends);
        p.blocked = std::move(blocked);
        p.codes = std::move(codes);
        NoteCodes(id, p, now);

        // Requests: what I no longer ask for is withdrawn, what I newly ask for
        // costs budget. A target that is away gets it when both are connected.
        for (const Id& old : p.outgoing) {
            if (wanted.count(old)) continue;
            auto it = players_.find(old);
            if (it != players_.end()) it->second.incoming.erase(id);
        }
        std::set<Id> outgoing;
        for (const Id& target : wanted)
            if (MayRequest(id, target, now)) outgoing.insert(target);
        p.outgoing = std::move(outgoing);
        for (const Id& target : p.outgoing) Deliver(id, p, target);
        // And the requests that were waiting for me.
        for (auto& [from, other] : players_)
            if (from != id && other.outgoing.count(id)) Deliver(from, other, id);
        for (auto it = p.incoming.begin(); it != p.incoming.end();) {
            auto from = players_.find(*it);
            const bool live = from != players_.end() && from->second.outgoing.count(id) && !p.blocked.count(*it) &&
                              !p.friends.count(*it) && p.inbox_open && MayAsk(*it, id, p);
            it = live ? std::next(it) : p.incoming.erase(it);
        }
    }

    // Remembers who gave whose code. The game drops a code once it has turned into a player, so the request
    // itself comes later, without it. Only codes within the hourly budget get here (MayTryCode).
    void NoteCodes(const Id& id, const Player& p, int64_t now) {
        const auto note = [&](const Id& giver, const std::set<std::string>& codes, const Id& owner, const Player& of) {
            if (giver == owner || codes.empty() || !of.code_enabled) return;
            if (!codes.count(CodeFor(owner.data(), of.code_epoch))) return;
            auto& given = Of(giver, now).gave_code;
            if (given.size() >= 256) given.clear();
            given[owner] = of.code_epoch;
        };
        for (const auto& [other, their] : players_) {
            note(id, p.codes, other, their);
            note(other, their.codes, id, p);
        }
    }
    // Whether `from` may ask `to`: a new code ends what the old one allowed.
    bool MayAsk(const Id& from, const Id& to, const Player& target) const {
        if (!target.code_only) return true;
        if (!target.code_enabled) return false;
        const auto limits = limits_.find(from);
        if (limits == limits_.end()) return false;
        const auto given = limits->second.gave_code.find(to);
        return given != limits->second.gave_code.end() && given->second == target.code_epoch;
    }

    void Deliver(const Id& from, const Player& sender, const Id& to) {
        auto it = players_.find(to);
        if (it == players_.end()) return;
        Player& target = it->second;
        if (!target.inbox_open || target.blocked.count(from) || sender.blocked.count(to) || target.friends.count(from) ||
            !MayAsk(from, to, target))
            return;
        if (target.incoming.size() < kMaxIncoming) target.incoming.insert(from);
    }

    std::map<Id, Player> players_;
    std::map<Id, Limits> limits_;
    std::map<std::pair<Id, Id>, Invite> invites_;  // (from, to)
};

}  // namespace larecomp::friends

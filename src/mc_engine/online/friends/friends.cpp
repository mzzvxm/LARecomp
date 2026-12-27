// SPDX-License-Identifier: GPL-3.0-only
#include "friends.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <deque>
#include <set>
#include <map>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <rex/memory/endian.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/xam/friends.h>
#include <rex/xam/title_channel.h>

#include "../protocol/identity_protocol.h"
#include "discord_rpc/discord_rpc.h"
#include "friend_visit.h"
#include "friends_list.h"
#include "friends_ui.h"
#include "picture.h"
#include "invite_join.h"
#include "larecomp_log.h"
#include "settings/immortal.h"
#include "mc_engine/online/identity/identity_client.h"
#include "mc_engine/online/identity/identity_store.h"
#include "mc_engine/online/identity/site_post.h"
#include "mc_engine/online/relay_info.h"
#include "mc_engine/online/server_alias.h"
#include "mc_engine/online/server_auto_control.h"
#include "mc_engine/online/server_auto_game.h"
#include "mc_engine/online/server_browser/browser_join.h"
#include "mc_engine/online/system_link.h"

static larecomp::friends::InviteJoin g_invite_join;

namespace larecomp::friends {
namespace {

struct Message {
    uint8_t type;
    std::vector<uint8_t> body;
};
std::mutex& g_mutex = larecomp::Leak<std::mutex>();
std::deque<Message>& g_inbox = larecomp::Leak<std::deque<Message>>();  // guarded by g_mutex

constexpr auto kTick = std::chrono::milliseconds(500);
constexpr auto kResend = std::chrono::seconds(1);
constexpr int kActionTries = 5;

struct Pending {
    ActionBody body{};
    int tries = 0;
    std::chrono::steady_clock::time_point due{};
};

uint64_t XuidOf(const Id& id) {
    uint8_t pub[kIdSize];
    std::memcpy(pub, id.data(), kIdSize);
    return identity::XuidFromPublicKey(pub);
}

// What the game's XAM calls are answered from (rex/xam/friends.h), published by
// the worker every tick, and what they ask it to do.
struct Shared {
    std::mutex mutex;
    std::vector<rex::xam::Friend> friends;
    std::vector<std::pair<uint64_t, Id>> ids;  // the friends, by XUID
    std::string code, invite_from, request_from, joinable, online;
    std::string buttons[rex::xam::FriendsPrompt::kButtons];  // the command of each button of the last box
    std::deque<std::string> commands;
    std::deque<Id> invites;
    std::deque<std::pair<std::string, Id>> actions;  // the window's buttons
    View view;
    std::deque<std::string> notices;
    Activity activity = Activity::kUnknown;
    std::string car;
    std::optional<std::string> new_about, new_favorite_car;  // from the card
    std::optional<Id> card;                                  // whose card was asked for
    std::optional<std::vector<uint8_t>> new_picture;
    std::optional<bool> show_pictures;
    std::set<Id> pictures_wanted;
};
Shared& g_shared = larecomp::Leak<Shared>();
std::atomic<bool> g_active{false};  // a relay with friends has answered
std::atomic<int64_t> g_box_seen{0};  // when the game last showed a message box, on NowMs's clock

size_t ListFriends(void*, rex::xam::Friend* out, size_t max) {
    std::lock_guard lock(g_shared.mutex);
    const size_t n = std::min(max, g_shared.friends.size());
    std::copy_n(g_shared.friends.begin(), n, out);
    return n;
}

void Prompt(void*, rex::xam::FriendsPrompt& out) {
    std::lock_guard lock(g_shared.mutex);
    const Shared& s = g_shared;
    std::string body, labels[rex::xam::FriendsPrompt::kButtons];
    for (std::string& command : g_shared.buttons) command.clear();
    auto button = [&](size_t i, const std::string& label, const std::string& command) {
        labels[i] = label;
        g_shared.buttons[i] = command;
    };
    if (!s.invite_from.empty()) {
        body = s.invite_from + " invites you to play.";
        button(0, "Join", "join " + s.invite_from);
        button(1, "Dismiss", "dismiss " + s.invite_from);
        button(2, "Close", "");
    } else if (!s.request_from.empty()) {
        body = s.request_from + " wants to be your friend.";
        button(0, "Accept", "accept " + s.request_from);
        button(1, "Decline", "decline " + s.request_from);
        button(2, "Close", "");
    } else {
        body = "Your friend code: " + (s.code.empty() ? "(not connected)" : s.code) +
               "\nOnline: " + (s.online.empty() ? "no friends" : s.online);
        if (!s.joinable.empty()) button(0, "Join " + s.joinable, "join " + s.joinable);
        button(1, "Close", "");
    }
    std::snprintf(out.body, sizeof(out.body), "%s", body.c_str());
    for (size_t i = 0; i < rex::xam::FriendsPrompt::kButtons; ++i)
        std::snprintf(out.buttons[i], sizeof(out.buttons[i]), "%s", labels[i].c_str());
}

void Choose(void*, size_t button) {
    std::lock_guard lock(g_shared.mutex);
    if (button < rex::xam::FriendsPrompt::kButtons && !g_shared.buttons[button].empty())
        g_shared.commands.push_back(g_shared.buttons[button]);
}

// The game's own invite: those of `xuids` that are friends get one over the relay.
bool Invite(const std::vector<uint64_t>& xuids) {
    std::lock_guard lock(g_shared.mutex);
    bool any = false;
    for (const uint64_t xuid : xuids)
        for (const auto& [known, id] : g_shared.ids)
            if (known == xuid && g_shared.invites.size() < 32) g_shared.invites.push_back(id), any = true;
    return any;
}

int64_t UnixNow() { return static_cast<int64_t>(std::time(nullptr)); }

const char* What(Event::Type type) {
    switch (type) {
        case Event::Type::kAccepted: return "accepted your friend request";
        case Event::Type::kRequest: return "wants to be your friend";
        case Event::Type::kInvite: return "invites you to play";
        case Event::Type::kOnline: return "is online";
    }
    return "";
}

class Worker {
 public:
    void Run() {
        // The identity is set up after the window: wait for it.
        while (!identity::Loaded() || identity::UserDataRoot().empty()) std::this_thread::sleep_for(kTick);
        const std::filesystem::path root = identity::UserDataRoot();
        const std::string tag = identity::KeyFingerprint();
        list_file_ = root / ListFileName(tag);
        // A list brought back with an identity backup replaces this one.
        std::filesystem::path restore = list_file_;
        restore += ".restore";
        std::error_code restore_ec;
        if (std::filesystem::exists(restore, restore_ec)) {
            std::filesystem::path old = list_file_;
            old += ".old";
            if (std::filesystem::exists(list_file_, restore_ec)) std::filesystem::rename(list_file_, old, restore_ec);
            std::filesystem::rename(restore, list_file_, restore_ec);
        }
        command_file_ = root / "friends_cmd.txt";
        status_file_ = root / "friends_status.txt";
        list_.Load(list_file_);
        {
            const identity::KeyPair keys = identity::Keys();
            std::memcpy(list_.self.data(), keys.pub, kIdSize);
        }
        picture_file_ = root / ("friends_picture_" + tag + ".bin");
        LoadOwnPicture();
        seq_ = static_cast<uint32_t>(UnixNow());
        action_seq_ = seq_;
        card_seq_ = seq_;

        auto next_sync = std::chrono::steady_clock::now();
        for (;;) {
            std::this_thread::sleep_for(kTick);
            const auto now = std::chrono::steady_clock::now();
            Receive();
            Commands();
            if (list_.sync_now || now >= next_sync) {
                next_sync = now + std::chrono::milliseconds(kSyncEveryMs);
                bool sent = false;
                {
                    std::lock_guard lock(g_shared.mutex);
                    list_.activity = g_shared.activity;
                    list_.car = g_shared.car;
                }
#ifndef REXGLUE_HAS_XEO3_TARGET
                list_.can_move = server_auto::OtherOfficial().has_value();
#endif
                for (auto& body : list_.BuildSync(++seq_)) sent = SendSigned(kSync, std::move(body)) || sent;
                // With every sync: the relay forgets the card when it forgets the player.
                send_card_ = true;
                // Offline, or the relay stopped answering: nobody is online as far as we know.
                if (!sent || now - heard_ > std::chrono::milliseconds(kStateStaleMs)) {
                    list_.live.clear();
                    server_ = Server::kNone;
                }
            }
            std::erase_if(fetch_, [&](const auto& pair) { return !list_.CanRead(pair.first); });
            if (!list_.CanRead(card_id_)) {
                card_id_ = {};
                card_known_ = false;
                card_about_.clear();
                card_car_.clear();
                card_tries_ = 0;
            }
            Card(now);
            Pictures(now);
            Invites();
            TickVisit();
            Resend(now);
            Website();
            Publish();
            if (list_.dirty && !list_.Save(list_file_)) LARECOMP_APP_WARN("[friends] the list could not be saved");
            WriteStatus();
        }
    }

 private:
    // The copy of the list on the website, for who turned it on (site_friends_core.h).
    void Website() {
        if (site_job_ && site_job_->done.load(std::memory_order_acquire)) {
            const identity::SiteReply reply = std::move(site_job_->reply);
            site_job_.reset();
            if (site_.state() == SiteShare::State::kShared && !reply.status)
                LARECOMP_APP_WARN("[friends] the website did not answer: {}", reply.why);
            std::vector<std::string> said;
            const std::vector<SiteWish> wishes = site_.Take(list_, reply.status, reply.body, UnixNow(), NowMs(), said);
            if (!wishes.empty()) {
                // Without the copy nothing is changed; the website asks again.
                if (KeepCopy())
                    SiteShare::Apply(list_, wishes, UnixNow(), said);
                else
                    LARECOMP_APP_WARN("[friends] no copy of the list could be kept: the website's changes wait");
            }
            identity::SiteAddress site;
            const std::string name = identity::ConfiguredSite(site) ? site.authority : std::string("the website");
            for (const std::string& line : said) {
                LARECOMP_APP_INFO("[friends] from {}: {}", name, line);
                Notify(name + ": " + line);
            }
        }
        if (site_job_ || !identity::KeyStored() || identity::RestartNeeded()) return;
        identity::SiteAddress site;
        if (!identity::ConfiguredSite(site)) return;
        std::optional<std::string> body = site_.Tick(list_, site, identity::Keys(), identity::Nick(),
                                                     server_ == Server::kOk, UnixNow(), NowMs());
        if (!body) return;
        site_job_ = std::make_shared<SiteJob>();
        try {
            std::thread([job = site_job_, site, body = std::move(*body)] {
                try {
                    job->reply = identity::PostToSite(site, kSiteFriendsPath, body, kSiteFriendsMostAnswer);
                } catch (const std::exception&) {
                    job->reply = {};
                }
                job->done.store(true, std::memory_order_release);
            }).detach();
        } catch (const std::exception&) {
            site_job_->done.store(true, std::memory_order_release);  // no answer: later
        }
    }

    // The list as it was before the website's first change of the day, next to it.
    bool KeepCopy() {
        std::filesystem::path copy = list_file_;
        copy += ".before-site";
        std::error_code ec;
        const auto when = std::filesystem::last_write_time(copy, ec);
        if (!ec && std::filesystem::file_time_type::clock::now() - when < std::chrono::hours(24)) return true;
        std::filesystem::path fresh = copy;
        fresh += ".new";
        List now = list_;
        if (!now.Save(fresh)) return false;
        std::filesystem::rename(fresh, copy, ec);
        return !ec;
    }

    void Receive() {
        std::deque<Message> inbox;
        {
            std::lock_guard lock(g_mutex);
            inbox.swap(g_inbox);
        }
        for (const Message& m : inbox) {
            if (m.type == kState) {
                StateHead head{};
                if (m.body.size() < sizeof(head)) continue;
                std::memcpy(&head, m.body.data(), sizeof(head));
                // The relay cannot echo a sequence until it has verified the player.
                if (head.status == kStateOk && head.seq != seq_) continue;
                if (head.status != kStateOk) list_.live.clear();
                heard_ = std::chrono::steady_clock::now();
                server_ = head.status == kStateOk            ? Server::kOk
                          : head.status == kStateNotVerified ? Server::kNotVerified
                                                             : Server::kNone;
                // A relay that restarted no longer knows us: the identity worker proves the name again.
                if (head.status == kStateOk) identity::AdmissionConfirmed();
                if (head.status == kStateNotVerified) identity::AdmissionLost();
                if (head.status == kStateOk && !g_active.exchange(true)) {
                    const rex::xam::FriendsHandlers handlers{nullptr, ListFriends, Prompt, Choose};
                    rex::xam::SetFriendsHandlers(&handlers);
                }
                if (head.status == kStateNotVerified && !told_unverified_) {
                    told_unverified_ = true;
                    LARECOMP_APP_WARN("[friends] this server has not verified the gamertag: no friends on it");
                }
                for (const Event& e : list_.TakeState(m.body.data(), m.body.size(), UnixNow())) {
                    LARECOMP_APP_INFO("[friends] {} {}", e.nick, What(e.type));
                    // A change of server for a join hears of everybody again: that is not news.
                    if (ReportedAgainAfterAMove(e.type) && std::chrono::steady_clock::now() < quiet_until_)
                        continue;
                    Notify(e.nick + " " + What(e.type) + ".");
                }
            } else if (m.type == kReply) {
                Reply(m.body);
            } else if (m.type == kProfile) {
                if (m.body.size() == sizeof(PictureData))
                    TakePicture(m.body);
                else
                    TakeCard(m.body);
            }
        }
    }

    void SendCard() {
        ProfileBody body{};
        body.seq = ++card_seq_;
        std::memcpy(body.about, list_.about.data(), std::min(list_.about.size(), kAboutSize - 1));
        std::memcpy(body.car, list_.favorite_car.data(), std::min(list_.favorite_car.size(), kCarSize - 1));
        const auto* bytes = reinterpret_cast<const uint8_t*>(&body);
        SendSigned(kProfile, {bytes, bytes + sizeof(body)});
    }

    void LoadOwnPicture() {
        std::ifstream in(picture_file_, std::ios::binary);
        std::vector<uint8_t> data(kPictureBytes + 1);
        in.read(reinterpret_cast<char*>(data.data()), data.size());
        if (size_t(in.gcount()) != kPictureBytes) return;
        data.resize(kPictureBytes);
        own_ = std::make_shared<Picture>(Picture{PictureHash(data.data(), data.size()), std::move(data)});
    }

    template <class Body>
    bool SendBody(uint8_t type, const Body& body) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(&body);
        return SendSigned(type, {bytes, bytes + sizeof(body)});
    }

    // The own picture goes up in parts, again every minute (the relay forgets
    // it with the player); friends' come down when the window draws them.
    void Pictures(std::chrono::steady_clock::time_point now) {
        std::optional<std::vector<uint8_t>> fresh;
        std::optional<bool> show;
        std::set<Id> wanted;
        {
            std::lock_guard lock(g_shared.mutex);
            // Leave edits queued behind any command received since Commands().
            if (g_shared.commands.empty() && g_shared.actions.empty()) fresh.swap(g_shared.new_picture);
            show.swap(g_shared.show_pictures);
            wanted.swap(g_shared.pictures_wanted);
        }
        if (show) list_.show_pictures = *show, list_.dirty = true;
        if (fresh && (fresh->empty() || fresh->size() == kPictureBytes)) {
            ++picture_changes_;
            if (!SavePicture(picture_file_, *fresh)) {
                picture_message_ = fresh->empty() ? "Could not remove the picture." : "Could not save the picture.";
            } else {
                clear_picture_ = fresh->empty();
                picture_message_ = clear_picture_ ? "Picture removed." : "Picture saved.";
                own_.reset();
                if (!clear_picture_)
                    own_ = std::make_shared<Picture>(Picture{PictureHash(fresh->data(), fresh->size()), std::move(*fresh)});
                upload_due_ = now;
                upload_part_ = 0;
            }
        }
        if (server_ != Server::kOk) {
            upload_due_ = now;
            upload_part_ = 0;
            return;
        }
        if (list_.CanUpload() && now >= upload_due_) {
            PictureSet set{};
            if (own_) {
                // A few parts a tick, under the relay's budget for one player.
                for (int i = 0; i < 4 && upload_part_ < kPictureParts; ++i, ++upload_part_) {
                    set.seq = ++card_seq_;
                    set.hash = own_->hash;
                    set.part = upload_part_;
                    set.parts = kPictureParts;
                    std::memcpy(set.data, own_->rgb565.data() + upload_part_ * kPictureChunk, kPictureChunk);
                    SendBody(kProfile, set);
                }
            } else if (clear_picture_) {
                set.seq = ++card_seq_;
                SendBody(kProfile, set);
                upload_part_ = kPictureParts;
            }
            if (!own_ || upload_part_ >= kPictureParts) {
                upload_part_ = 0;
                upload_due_ = now + std::chrono::seconds(60);
            }
        }
        if (!list_.show_pictures) return;
        // One ask a tick: again in 3 s while nothing came, in a minute once it did.
        for (const Id& id : wanted) {
            if (!list_.CanRead(id)) continue;
            Fetch& f = fetch_[id];
            if (now < f.due) continue;
            f.due = now + std::chrono::seconds(3);
            PictureGet get{};
            get.seq = ++card_seq_;
            std::memcpy(get.id, id.data(), kIdSize);
            get.have = f.picture ? f.picture->hash : 0;
            SendBody(kProfileGet, get);
            break;
        }
    }

    void TakePicture(const std::vector<uint8_t>& body) {
        PictureData d{};
        std::memcpy(&d, body.data(), sizeof(d));
        Id id;
        std::memcpy(id.data(), d.id, kIdSize);
        const auto it = fetch_.find(id);
        if (it == fetch_.end()) return;
        Fetch& f = it->second;
        const auto rest = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        if (!d.parts) {
            f.picture.reset();
            f.due = rest;
            return;
        }
        if (d.parts != kPictureParts || d.part >= kPictureParts) return;
        if (d.hash != f.hash) {
            f.hash = d.hash;
            f.mask = 0;
            f.staging.assign(kPictureBytes, 0);
        }
        if (f.staging.size() != kPictureBytes) return;
        std::memcpy(f.staging.data() + d.part * kPictureChunk, d.data, kPictureChunk);
        f.mask |= 1u << d.part;
        if (f.mask != (1u << kPictureParts) - 1) return;
        if (PictureHash(f.staging.data(), f.staging.size()) == f.hash)
            f.picture = std::make_shared<Picture>(Picture{f.hash, std::move(f.staging)});
        f.staging.clear();
        f.hash = 0;
        f.due = rest;
    }

    // The card's edits, and the get for the friend being looked at.
    void Card(std::chrono::steady_clock::time_point now) {
        std::optional<std::string> about, car;
        std::optional<Id> wanted;
        {
            std::lock_guard lock(g_shared.mutex);
            if (g_shared.commands.empty() && g_shared.actions.empty()) {
                about.swap(g_shared.new_about);
                car.swap(g_shared.new_favorite_car);
            }
            wanted.swap(g_shared.card);
        }
        if (about) list_.about = CleanText(*about, kAboutSize - 1), list_.dirty = true;
        if (car) list_.favorite_car = CleanText(*car, kCarSize - 1), list_.dirty = true;
        if (about || car) send_card_ = true;
        if (send_card_ && server_ == Server::kOk && list_.CanUpload()) {
            SendCard();
            send_card_ = false;
        }
        if (wanted && list_.CanRead(*wanted)) {
            card_id_ = *wanted;
            card_known_ = false;
            card_about_.clear();
            card_car_.clear();
            card_tries_ = 3;
            card_due_ = now;
        }
        if (!card_tries_ || now < card_due_ || server_ != Server::kOk) return;
        --card_tries_;
        card_due_ = now + kResend;
        ProfileGetBody get{};
        get.seq = ++card_seq_;
        std::memcpy(get.id, card_id_.data(), kIdSize);
        const auto* bytes = reinterpret_cast<const uint8_t*>(&get);
        SendSigned(kProfileGet, {bytes, bytes + sizeof(get)});
    }

    void TakeCard(const std::vector<uint8_t>& body) {
        ProfileData card{};
        if (body.size() != sizeof(card)) return;
        std::memcpy(&card, body.data(), sizeof(card));
        if (std::memcmp(card.id, card_id_.data(), kIdSize)) return;
        card_tries_ = 0;
        card_known_ = card.known != 0;
        card_about_ = CleanText({card.about, kAboutSize}, kAboutSize - 1);
        card_car_ = CleanText({card.car, kCarSize}, kCarSize - 1);
    }

    void Reply(const std::vector<uint8_t>& body) {
        ReplyBody reply{};
        if (body.size() != sizeof(reply) || !action_) return;
        std::memcpy(&reply, body.data(), sizeof(reply));
        if (reply.seq != action_->body.seq || reply.op != action_->body.op) return;
        Id friend_id;
        std::memcpy(friend_id.data(), action_->body.id, kIdSize);
        action_.reset();
        if (reply.op != static_cast<uint8_t>(Op::kJoin)) return;
        if (visit_.Busy() && friend_id == visit_id_) Carry(visit_.Joined(reply.ok && reply.host_vip, NowMs()));
        if (!reply.ok || !reply.host_vip) {
            LARECOMP_APP_INFO("[friends] that session cannot be joined now");
            return;
        }
        // The game's own handling of an accepted invite: its confirmation box, then the join.
        g_invite_join.Accept(reply.host_vip);
        rex::xam::AcceptGameInvite(XuidOf(friend_id), reply.host_vip);
    }

    void Commands() {
        std::vector<std::string> lines;
        {
            std::lock_guard lock(g_shared.mutex);
            lines.assign(g_shared.commands.begin(), g_shared.commands.end());
            g_shared.commands.clear();
        }
        std::error_code ec;
        if (std::filesystem::exists(command_file_, ec)) {
            std::vector<std::string> read;
            {
                std::ifstream in(command_file_);
                std::string line;
                while (read.size() < 16 && std::getline(in, line))
                    if (!line.empty() && line.size() <= 64) read.push_back(line);
            }
            std::filesystem::remove(command_file_, ec);
            // Still held by the editor when it could not be removed: next tick.
            if (!ec) lines.insert(lines.end(), read.begin(), read.end());
        }
        for (const std::string& line : lines) Carry(list_.Run(line, UnixNow()));
        std::deque<std::pair<std::string, Id>> actions;
        {
            std::lock_guard lock(g_shared.mutex);
            actions.swap(g_shared.actions);
        }
        for (const auto& [verb, id] : actions) Carry(list_.Act(verb, id, UnixNow()));
    }

    void Carry(const Command& c) {
        LARECOMP_APP_INFO("[friends] {}", c.reply);
        reply_ = c.reply;
        ++replies_;
        if (!c.op) return;
        const auto live = list_.live.find(c.target);
        if (*c.op == Op::kJoin && live != list_.live.end() && (live->second.flags & kElsewhere))
            StartVisit(c.target, live->second.nick);
        else
            Act(*c.op, c.target);
    }

    // ---- joining a friend on the other official server (friend_visit.h) ----

    static int64_t NowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    static void Notify(const std::string& text) {
        std::lock_guard lock(g_shared.mutex);
        if (g_shared.notices.size() < 8) g_shared.notices.push_back(text);
    }

#ifdef REXGLUE_HAS_XEO3_TARGET
    void StartVisit(const Id&, const std::string&) {}
    void TickVisit() {}
    void Carry(const Visit::Out&) {}
#else
    void StartVisit(const Id& id, const std::string& nick) {
        const std::optional<std::string> other = server_auto::OtherOfficial();
        // Still at the game's box from the last one: the server to go back to is the first.
        const bool again = visit_.step() == Visit::Step::kEntering;
        if (!other || (visit_.Busy() && !again)) return;
        if (!again) {
            std::string host;
            uint16_t port = 0;
            relay_info::ConfiguredServer(host, port);
            visit_from_ = server_alias::ShownHost(host) + ":" + std::to_string(port);
        }
        visit_to_ = *other;
        visit_id_ = id;
        Carry(visit_.Start(nick, NowMs(), VisitFacts()));
    }

    bool OnServer(const std::string& address) const {
        std::string host;
        uint16_t port = 0;
        relay_info::ConfiguredServer(host, port);
        return server_alias::ShownHost(host) + ":" + std::to_string(port) == address;
    }

    Visit::Facts VisitFacts() {
        Visit::Facts f;
        f.online = SystemLinkOnlineConnected() || SystemLinkOnlinePending() > 0;
        f.session_up = SystemLinkSessionUp();
        f.pending = SystemLinkOnlinePending() != 0;
        f.on_target = SystemLinkOnlineConnected() && OnServer(visit_to_);
        f.heard = server_ == Server::kOk;
        f.box = NowMs() - g_box_seen.load() < 3000;
        const auto live = list_.live.find(visit_id_);
        f.flags = live == list_.live.end() ? 0 : live->second.flags;
        if (reach_) f.reach = static_cast<Visit::Reach>(reach_->load());
        return f;
    }

    void TickVisit() {
        if (!visit_.Busy()) return;
        // Quiet about who is online until a while after the last change of server.
        quiet_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        Carry(visit_.Tick(NowMs(), VisitFacts()));
    }

    void Carry(const Visit::Out& out) {
        if (!out.say.empty()) {
            LARECOMP_APP_INFO("[friends] {}", out.say);
            reply_ = out.say;
            ++replies_;
            Notify(out.say);
        }
        switch (out.act) {
            case Visit::Do::kAsk: AskServer(visit_to_); break;
            case Visit::Do::kMove: Move(visit_to_); break;
            case Visit::Do::kReturn: Move(visit_from_); break;
            case Visit::Do::kLook:
                list_.live.clear();
                server_ = Server::kNone;
                list_.sync_now = true;
                break;
            case Visit::Do::kJoin: Act(Op::kJoin, visit_id_); break;
            case Visit::Do::kNothing: break;
        }
    }

    void Move(const std::string& address) {
        const bool taken = SystemLinkRelayRequest(address, true);
        if (taken) server_auto::Visiting();
        visit_.Moved(taken);
    }

    // Whether the friend's server takes this player, asked off this thread.
    void AskServer(const std::string& address) {
        reach_ = std::make_shared<std::atomic<int>>(static_cast<int>(Visit::Reach::kUnknown));
        const std::string host = address.substr(0, address.rfind(':'));
        std::thread([reach = reach_, host] {
            server_auto::Answer last;
            server_auto::Probe(host, server_auto::kRelayPort, [&](const server_auto::Answer& a) {
                last = a;
                if (!a.answered) return;
                const Visit::Reach r = !a.compatible                              ? Visit::Reach::kOtherVersion
                                       : a.players >= server_auto::kFullPlayers ? Visit::Reach::kFull
                                                                                : Visit::Reach::kFine;
                reach->store(static_cast<int>(r));
            });
            if (!last.answered) reach->store(static_cast<int>(Visit::Reach::kDown));
        }).detach();
    }
#endif

    // One action at a time: the next one replaces a pending one.
    void Act(Op op, const Id& target) {
        Pending p;
        p.body.seq = ++action_seq_;
        p.body.op = static_cast<uint8_t>(op);
        std::memcpy(p.body.id, target.data(), kIdSize);
        action_ = p;
    }

    void Invites() {
        if (action_) return;  // one in flight at a time
        std::optional<Id> next;
        {
            std::lock_guard lock(g_shared.mutex);
            if (!g_shared.invites.empty()) next = g_shared.invites.front(), g_shared.invites.pop_front();
        }
        if (next) Act(Op::kInvite, *next);
    }

    void Publish() {
        std::vector<rex::xam::Friend> friends;
        std::vector<std::pair<uint64_t, Id>> ids;
        std::string invite_from, request_from, joinable, online;
        for (const auto& [id, c] : list_.contacts) {
            if (c.kind != Kind::kFriend) continue;
            const auto live = list_.live.find(id);
            const uint16_t flags = live == list_.live.end() ? 0 : live->second.flags;
            rex::xam::Friend f;
            f.xuid = XuidOf(id);
            std::snprintf(f.gamertag, sizeof(f.gamertag), "%s", c.nick.c_str());
            if (flags & kOnline) {
                f.state = rex::xam::kFriendOnline;
                if (flags & (kRoomOpen | kInMyRoom)) f.state |= rex::xam::kFriendPlaying;
                if (flags & kRoomOpen) f.state |= rex::xam::kFriendJoinable;
                online += (online.empty() ? "" : ", ") + c.nick;
            }
            if (flags & kInvited) invite_from = c.nick;
            if ((flags & kRoomOpen) && !(flags & kInMyRoom)) joinable = c.nick;
            friends.push_back(f);
            ids.push_back({f.xuid, id});
        }
        for (const auto& [id, l] : list_.live)
            if ((l.flags & kIncoming) && !list_.contacts.count(id)) request_from = l.nick;

        View view = MakeView();

        std::lock_guard lock(g_shared.mutex);
        view.driving = g_shared.car;
        g_shared.view = std::move(view);
        g_shared.friends = std::move(friends);
        g_shared.ids = std::move(ids);
        g_shared.code = list_.my_code;
        g_shared.invite_from = std::move(invite_from);
        g_shared.request_from = std::move(request_from);
        g_shared.joinable = std::move(joinable);
        g_shared.online = std::move(online);
    }

    View MakeView() const {
        View v;
        v.server = server_;
        v.code = list_.code_enabled ? list_.my_code : std::string();
        v.visibility = list_.visibility;
        v.policy = list_.policy;
        v.inbox_open = list_.inbox_open;
        v.code_enabled = list_.code_enabled;
        v.show_last_seen = list_.show_last_seen;
        v.show_presence = list_.show_presence;
        v.add_policy = list_.AddPolicy();
        v.add_text = list_.AddPolicyText();
        v.share_site = list_.share_site;
        v.site_stopping = list_.site_stop;
        v.site = site_.state();
        v.reply = reply_;
        v.replies = replies_;
        v.own_picture = own_;
        v.picture_changes = picture_changes_;
        v.picture_message = picture_message_;
        v.show_pictures = list_.show_pictures;
        if (list_.show_pictures)
            for (const auto& [id, f] : fetch_)
                if (f.picture) v.pictures[id] = f.picture;
        {
            const identity::KeyPair keys = identity::Keys();
            std::memcpy(v.self.id.data(), keys.pub, kIdSize);
            v.self.nick = identity::Nick();
            v.self.xuid = identity::Xuid();
        }
        v.about = list_.about;
        v.favorite_car = list_.favorite_car;
        v.card_id = card_id_;
        v.card_known = card_known_;
        v.card_about = card_about_;
        v.card_car = card_car_;
        const auto flags = [&](const Id& id) -> uint16_t {
            const auto it = list_.live.find(id);
            return it == list_.live.end() ? 0 : it->second.flags;
        };
        for (const auto& [id, c] : list_.contacts) {
            Person p{id, c.nick, flags(id), c.favorite, c.since, c.last_seen, 0};
            if (const auto it = list_.live.find(id); it != list_.live.end()) {
                p.activity = it->second.activity;
                p.car = it->second.car;
            }
            if (c.kind == Kind::kFriend) v.friends.push_back(p);
            if (c.kind == Kind::kPendingOut) v.sent.push_back(p);
            if (c.kind == Kind::kBlocked) v.blocked.push_back(p);
        }
        for (const auto& [id, l] : list_.live)
            if ((l.flags & kIncoming) && !list_.contacts.count(id)) v.incoming.push_back({id, l.nick, l.flags});
        for (const auto& [id, r] : list_.recents)
            if (!list_.contacts.count(id))
                v.recent.push_back({id, r.nick, flags(id), false, 0, 0, r.when, Activity::kUnknown, {}, r.guest});
        v.waiting.assign(list_.codes.begin(), list_.codes.end());
        for (auto* people : {&v.friends, &v.incoming, &v.sent, &v.recent, &v.blocked})
            for (Person& p : *people) p.xuid = XuidOf(p.id);
        // Invites first, then favorites, then whoever is online.
        const auto rank = [](const Person& p) {
            return (p.flags & kInvited ? 0 : 4) + (p.favorite ? 0 : 2) + (p.flags & kOnline ? 0 : 1);
        };
        std::stable_sort(v.friends.begin(), v.friends.end(),
                         [&](const Person& a, const Person& b) { return rank(a) < rank(b); });
        std::sort(v.recent.begin(), v.recent.end(), [](const Person& a, const Person& b) { return a.when > b.when; });
        return v;
    }

    void Resend(std::chrono::steady_clock::time_point now) {
        if (!action_ || now < action_->due) return;
        if (action_->tries++ >= kActionTries) {
            LARECOMP_APP_WARN("[friends] the server did not answer");
            action_.reset();
            return;
        }
        action_->due = now + kResend;
        const auto* bytes = reinterpret_cast<const uint8_t*>(&action_->body);
        SendSigned(kAction, {bytes, bytes + sizeof(action_->body)});
    }

    static bool SendSigned(uint8_t type, std::vector<uint8_t> body) {
        const identity::KeyPair keys = identity::Keys();
        SignBody(type, body, keys.secret);
        return rex::xam::SendTitleMessage(type, body.data(), body.size());
    }

    void WriteStatus() {
        std::string status = list_.Describe(UnixNow());
        if (status == last_status_) return;
        std::ofstream out(status_file_, std::ios::trunc);
        if (out << status) last_status_ = std::move(status);
    }

    List list_;
    struct SiteJob {
        std::atomic<bool> done{false};
        identity::SiteReply reply;
    };
    SiteShare site_;
    std::shared_ptr<SiteJob> site_job_;
    std::filesystem::path list_file_, command_file_, status_file_;
    struct Fetch {
        std::shared_ptr<const Picture> picture;
        std::vector<uint8_t> staging;
        uint32_t hash = 0, mask = 0;
        std::chrono::steady_clock::time_point due{};
    };
    std::filesystem::path picture_file_;
    std::shared_ptr<const Picture> own_;
    std::map<Id, Fetch> fetch_;
    std::chrono::steady_clock::time_point upload_due_{};
    uint16_t upload_part_ = 0;
    // Also from the start: a picture removed just before the game closed may still be on the relay.
    bool clear_picture_ = true;
    uint32_t picture_changes_ = 0;
    std::string picture_message_;
    std::string last_status_;
    std::string reply_;
    uint32_t replies_ = 0;
    Server server_ = Server::kNone;
    std::optional<Pending> action_;
    Visit visit_;
    Id visit_id_{};
    std::string visit_from_, visit_to_;
    std::shared_ptr<std::atomic<int>> reach_;
    std::chrono::steady_clock::time_point quiet_until_{};
    Id card_id_{};
    bool send_card_ = false;
    bool card_known_ = false;
    std::string card_about_, card_car_;
    int card_tries_ = 0;
    std::chrono::steady_clock::time_point card_due_{};
    uint32_t card_seq_ = 0;
    uint32_t seq_ = 0, action_seq_ = 0;
    std::chrono::steady_clock::time_point heard_{};
    bool told_unverified_ = false;
};

}  // namespace

View GetView() {
    std::lock_guard lock(g_shared.mutex);
    return g_shared.view;
}

bool TakeNotice(std::string& out) {
    std::lock_guard lock(g_shared.mutex);
    if (g_shared.notices.empty()) return false;
    out = std::move(g_shared.notices.front());
    g_shared.notices.pop_front();
    return true;
}

void Do(const std::string& line) {
    std::lock_guard lock(g_shared.mutex);
    if (g_shared.commands.size() < 16) g_shared.commands.push_back(line);
}

void Do(const std::string& verb, const Id& id) {
    std::lock_guard lock(g_shared.mutex);
    if (g_shared.actions.size() < 16) g_shared.actions.emplace_back(verb, id);
}

void SetAbout(const std::string& text) {
    std::lock_guard lock(g_shared.mutex);
    g_shared.new_about = text;
}

void SetFavoriteCar(const std::string& car) {
    std::lock_guard lock(g_shared.mutex);
    g_shared.new_favorite_car = car;
}

void SetPicture(std::vector<uint8_t> rgb565) {
    std::lock_guard lock(g_shared.mutex);
    g_shared.new_picture = std::move(rgb565);
}

void SetShowPictures(bool show) {
    std::lock_guard lock(g_shared.mutex);
    g_shared.show_pictures = show;
}

void WantPicture(const Id& id) {
    std::lock_guard lock(g_shared.mutex);
    g_shared.pictures_wanted.insert(id);
}

void RequestProfile(const Id& id) {
    std::lock_guard lock(g_shared.mutex);
    g_shared.card = id;
}

void Start() {
    static bool started = false;
    if (started) return;
    started = true;
    std::thread([] { larecomp::Leak<Worker>().Run(); }).detach();
}

void GuestTick() {
    static auto next = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (browser::ModalMessageUp())
        g_box_seen.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
    if (now < next) return;
    next = now + std::chrono::seconds(2);
    Activity activity = Activity::kMenu;
    switch (RpcActivity()) {
        case LarecompDiscordState::FreeRoam:
        case LarecompDiscordState::Pause: activity = Activity::kFreeRoam; break;
        case LarecompDiscordState::Race: activity = Activity::kRace; break;
        case LarecompDiscordState::Garage: activity = Activity::kGarage; break;
        default: break;
    }
    char car[64] = {};
    if (activity != Activity::kMenu) RpcVehicleName(car, sizeof(car));
    std::lock_guard lock(g_shared.mutex);
    g_shared.activity = activity;
    g_shared.car = car;
}

void OnTitleMessage(uint8_t type, const uint8_t* body, size_t len) {
    if ((type != kState && type != kReply && type != kProfile) || len > kBodyMax) return;
    std::lock_guard lock(g_mutex);
    if (g_inbox.size() < 64) g_inbox.push_back({type, std::vector<uint8_t>(body, body + len)});
}

}  // namespace larecomp::friends

// The game's FRIENDS LIST, a jump to XamShowFriendsUI. The system call there
// holds the game thread until its box is answered, and the box is never drawn
// with that thread stopped. Ours returns at once.
// The invite event, before the game copies its request into the network
// manager for confirmation. With the machine address it joins by System Link.
REX_EXTERN(__imp__rex_sub_8226C120);
extern "C" REX_FUNC(rex_sub_8226C120) {
    if (ctx.r4.u32 >= 0x10000u) g_invite_join.Prepare(base + ctx.r4.u32);
    __imp__rex_sub_8226C120(ctx, base);
}

REX_EXTERN(__imp__sub_82131C20);
extern "C" REX_FUNC(sub_82131C20) {
    larecomp::FriendsWindowOpen();
    ctx.r3.u64 = 0;
}

// The game's GAMER CARD, a jump to XamShowGamerCardUIForXUID (r3 = user, r4 = XUID).
// There is no system screen for it here: our player card opens instead.
REX_EXTERN(__imp__rex_sub_82131C28);
extern "C" REX_FUNC(rex_sub_82131C28) {
    larecomp::FriendsCardOpen(ctx.r4.u64);
    ctx.r3.u64 = 0;
}

// The game's XInviteSend wrapper: r4 holds the count at +20, 16 bytes per
// invitee from +24 with the XUID at +8. Returns whether it was sent.
REX_EXTERN(__imp__rex_sub_824E3690);
extern "C" REX_FUNC(rex_sub_824E3690) {
    const uint32_t invite = ctx.r4.u32;
    if (!larecomp::friends::g_active || !invite) {
        __imp__rex_sub_824E3690(ctx, base);
        return;
    }
    const uint32_t count = rex::memory::load_and_swap<uint32_t>(base + invite + 20);
    std::vector<uint64_t> xuids;
    for (uint32_t i = 0; i < count && i < 32; ++i) xuids.push_back(rex::memory::load_and_swap<uint64_t>(base + invite + 24 + 16 * i + 8));
    ctx.r3.u64 = larecomp::friends::Invite(xuids) ? 1 : 0;
}

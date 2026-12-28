// SPDX-License-Identifier: GPL-3.0-only
// The friend list against the relay's rules, with the messages passed by hand.
// Build and run: cmake --build <dir> --target larecomp_friends_test

#include <cstdio>
#include <fstream>
#include <iterator>

#include "../relay_server/friends_service.h"
#include "friend_visit.h"
#include "friends_list.h"
#include "picture_cache.h"
#include "picture.h"
#include "invite_join.h"
#include "site_friends_core.h"

using namespace larecomp::friends;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(x)                                               \
    do {                                                       \
        ++g_checks;                                            \
        if (!(x)) {                                            \
            ++g_failed;                                        \
            std::printf("FAIL line %d: %s\n", __LINE__, #x);   \
        }                                                      \
    } while (0)

struct Player {
    Id id{};
    Member member;
    List list;
    uint32_t seq = 0, action = 100;
    std::vector<Event> events;
};

struct World {
    Service service;
    std::vector<Player*> players;
    int64_t now = 1000000;

    void Join(Player& p, const char* nick, uint8_t key, uint32_t room, uint32_t host) {
        p.id.fill(key);
        p.member.id = p.id;
        p.member.nick = nick;
        p.member.room = room;
        p.member.host_vip = host;
        players.push_back(&p);
    }
    std::vector<Member> Online() const {
        std::vector<Member> v;
        for (const Player* p : players) v.push_back(p->member);
        return v;
    }
    void Sync(Player& p) {
        bool done = false;
        for (const auto& body : p.list.BuildSync(++p.seq)) done = service.Sync(p.id, body.data(), body.size(), now);
        if (!done) return;
        for (const auto& body : service.State(p.id, Online(), now))
            for (const Event& e : p.list.TakeState(body.data(), body.size(), now)) p.events.push_back(e);
    }
    // Two rounds: what one says in the first, the others hear in the second.
    void Round() {
        now += kSyncEveryMs;
        for (int i = 0; i < 2; ++i)
            for (Player* p : players) Sync(*p);
    }
    ReplyBody Do(Player& p, const std::string& command) {
        const Command c = p.list.Run(command, now);
        ReplyBody reply{};
        if (!c.op) return reply;
        ActionBody a{};
        a.seq = ++p.action;
        a.op = static_cast<uint8_t>(*c.op);
        std::memcpy(a.id, c.target.data(), kIdSize);
        service.Action(p.id, reinterpret_cast<const uint8_t*>(&a), sizeof(a), Online(), now, reply);
        return reply;
    }
};

uint16_t Flags(const Player& p, const Player& other) {
    const auto it = p.list.live.find(other.id);
    return it == p.list.live.end() ? 0 : it->second.flags;
}
bool IsFriend(const Player& p, const Player& other) {
    const auto it = p.list.contacts.find(other.id);
    return it != p.list.contacts.end() && it->second.kind == Kind::kFriend;
}

// Who takes requests by code only: the relay keeps the others away, and tells nobody.
void CodeOnly() {
    World w;
    Player ana, bob, eve;
    w.Join(ana, "Ana", 1, 10, 0);
    w.Join(bob, "Bob", 2, 10, 0);
    w.Join(eve, "Eve", 3, 10, 0);
    w.Round();
    CHECK(bob.list.recents.count(ana.id) == 1);
    const std::string guessed = CodeFor(ana.id.data(), 0);
    CHECK(ana.list.my_code == guessed);  // what anybody of her session could work out

    // A request made before is not shown any more either.
    eve.list.Act("add", ana.id, w.now);
    w.Round();
    CHECK(Flags(ana, eve) & kIncoming);
    ana.list.recents.clear();
    ana.list.Run("add_policy code", w.now);
    CHECK(ana.list.code_epoch != 0 && ana.list.code_epoch != 1 && ana.list.code_enabled && ana.list.inbox_open);
    w.Round();
    CHECK(ana.list.my_code != guessed && ana.list.my_code != CodeFor(ana.id.data(), 1));
    CHECK(!(Flags(ana, eve) & kIncoming));

    // Met in a session, a changed game that asks anyway, the old code, a wrong one: nothing arrives.
    bob.list.recents.clear();
    w.Round();
    CHECK(!bob.list.recents.count(ana.id));
    CHECK(ana.list.recents.count(bob.id) == 1);
    bob.list.Act("add", ana.id, w.now);
    bob.list.Run("add " + guessed, w.now);
    bob.list.Run("add ABCDEFGH23", w.now);
    w.Round();
    w.Round();
    CHECK(!ana.list.live.count(bob.id) || !(Flags(ana, bob) & kIncoming));
    CHECK(ana.events.size() == 1);  // Eve's, from before

    // Her code lets him in, also when the relay starts over meanwhile.
    bob.list.Act("remove", ana.id, w.now);
    bob.list.codes.clear();
    bob.list.Run("add " + ana.list.my_code, w.now);
    w.Round();  // the code turns into her
    w.Round();
    CHECK(Flags(ana, bob) & kIncoming);
    w.service = Service();
    w.Round();
    CHECK(Flags(ana, bob) & kIncoming);
    // A new code takes it back.
    const Player before = bob;
    ana.list.Run("newcode", w.now);
    w.Round();
    CHECK(!(Flags(ana, bob) & kIncoming));
    bob = before;
    w.players[1] = &bob;
    bob.seq += 100;
    bob.list.Act("remove", ana.id, w.now);
    w.Round();
    bob.list.Run("add " + ana.list.my_code, w.now);
    w.Round();  // the code turns into her
    w.Round();
    ana.list.Run("accept Bob", w.now);
    w.Round();
    w.Round();
    CHECK(IsFriend(ana, bob) && IsFriend(bob, ana) && (Flags(bob, ana) & kOnline));
    CHECK(bob.list.contacts.at(ana.id).via.empty());

    // She can still ask others, and both that ask each other are friends.
    ana.list.Act("add", eve.id, w.now);
    w.Round();
    w.Round();
    CHECK(IsFriend(ana, eve) && IsFriend(eve, ana));

    // Written down and read back.
    const auto file = std::filesystem::temp_directory_path() / "larecomp_friends_list_test.txt";
    bob.list.Act("remove", eve.id, w.now);
    w.Round();
    bob.list.Run("add " + eve.list.my_code, w.now);
    w.Round();  // the code turns into her
    w.Round();
    bob.list.share_site = true;
    bob.list.site_done = 1234567890123456;
    bob.list.Run("add_policy met", w.now);
    CHECK(bob.list.Save(file));
    List again;
    again.Load(file);
    CHECK(again.contacts.at(eve.id).via == eve.list.my_code && !again.contacts.at(eve.id).via.empty());
    CHECK(again.share_site && !again.site_start && again.site_done == 1234567890123456 && !again.by_name);
    CHECK(ana.list.Save(file));
    List hers;
    hers.Load(file);
    CHECK(hers.code_only && hers.code_epoch == ana.list.code_epoch && !hers.share_site);
    // A list from before this: nothing is shared, requests as they were.
    {
        std::ofstream out(file, std::ios::trunc);
        out << "friends 1\nset 0 0 1 1 0 7 1\n";
    }
    List old;
    old.Load(file);
    CHECK(!old.share_site && !old.code_only && old.code_epoch == 7 && std::string(old.AddPolicy()) == "name");
    std::filesystem::remove(file);
}

// What goes to the website about a friend: only a name, unless that friend shares with it too.
void OnSite() {
    World w;
    Player ana, bob, eve;
    w.Join(ana, "Ana", 1, 10, 100);
    w.Join(bob, "Bob", 2, 20, 200);
    w.Join(eve, "Eve", 3, 30, 0);
    const auto friends = [](Player& a, Player& b) {
        a.list.contacts[b.id] = {Kind::kFriend, b.member.nick, false, 1, 0};
        b.list.contacts[a.id] = {Kind::kFriend, a.member.nick, false, 1, 0};
    };
    friends(ana, bob);
    friends(ana, eve);
    for (Player* p : {&ana, &bob, &eve}) {
        p->list.car = "Audi R8";
        p->list.activity = Activity::kRace;
        p->list.show_last_seen = true;
    }
    const auto row = [](const Player& of, const Player& about) {
        const std::string text = SiteListText(of.list, true), key = "f\t" + List::Hex(about.id) + "\t";
        const size_t at = text.find(key);
        return at == std::string::npos ? std::string("none") : text.substr(at + key.size(), text.find('\n', at) - at - key.size());
    };
    const std::string bare = "0\t0\t0\t\t";

    // Only she turned it on: his game is not told, and hers has nothing of his to send.
    ana.list.Run("share on", w.now);
    w.Round();
    CHECK((Flags(ana, bob) & kOnline) && ana.list.live.at(bob.id).car == "Audi R8");
    CHECK(!(Flags(ana, bob) & kOnSite) && !(Flags(bob, ana) & kOnSite));
    CHECK(ana.list.contacts.at(bob.id).last_seen != 0);
    CHECK(row(ana, bob) == bare + "Bob" && row(ana, eve) == bare + "Eve");

    // He does too: his goes, hers goes to him, and Eve is still a name.
    bob.list.Run("share on", w.now);
    w.Round();
    CHECK((Flags(ana, bob) & kOnSite) && (Flags(bob, ana) & kOnSite) && !(Flags(eve, ana) & kOnSite));
    CHECK(row(ana, bob) == "14\t2\t" + std::to_string(w.now) + "\tAudi R8\tBob");
    CHECK(row(ana, eve) == bare + "Eve");

    // Away, he is still one who shares, also after her game starts again.
    const auto file = std::filesystem::temp_directory_path() / "larecomp_friends_onsite_test.txt";
    const int64_t seen = ana.list.contacts.at(bob.id).last_seen;
    w.players = {&ana, &eve};
    w.Round();
    CHECK(!ana.list.live.count(bob.id) && row(ana, bob) == "8\t0\t" + std::to_string(seen) + "\t\tBob");
    CHECK(ana.list.Save(file));
    Player again;
    again.list.Load(file);
    CHECK(again.list.contacts.at(bob.id).on_site && !again.list.contacts.at(eve.id).on_site);
    std::filesystem::remove(file);

    // He hides what he does: that stays out too. Turned off: back to a name.
    w.players = {&ana, &bob, &eve};
    bob.list.show_presence = false;
    w.Round();
    CHECK(row(ana, bob).rfind("14\t0\t", 0) == 0 && row(ana, bob).find("Audi") == std::string::npos);
    bob.list.show_presence = true;
    bob.list.sync_now = false;
    bob.list.Run("share off", w.now);
    CHECK(bob.list.sync_now);  // does not wait for the next round
    w.Round();
    CHECK((Flags(ana, bob) & kOnline) && row(ana, bob) == bare + "Bob");
}

// The website's side of things, by hand.
void Website() {
    namespace id = larecomp::identity;
    id::KeyPair keys;
    uint8_t seed[32] = {5};
    crypto_eddsa_key_pair(keys.secret, keys.pub, seed);
    id::SiteAddress site;
    CHECK(id::ParseSite("https://larecomp.com", site));
    const int64_t start = 1798000000;
    List list;
    std::memcpy(list.self.data(), keys.pub, kIdSize);
    Id bo, cy, di, ed;
    bo.fill(1), cy.fill(2), di.fill(3), ed.fill(4);
    list.contacts[bo] = {Kind::kFriend, "Bo", true, 1, 1797000000, "", true};
    list.contacts[cy] = {Kind::kBlocked, "Cy", false, 1, 0};
    list.live[bo] = {"Bo", uint16_t(kMutual | kOnline | kRoomOpen), Activity::kRace, "Audi R8"};
    list.live[di] = {"Di", kIncoming, Activity::kUnknown, ""};
    list.live[ed] = {"Ed", kInMyRoom, Activity::kUnknown, ""};
    SiteShare share;
    int64_t now = start, ms = 1000;
    std::vector<std::string> said;
    const auto tick = [&] { return share.Tick(list, site, keys, "Ana", true, now, ms); };
    const auto pass = [&](int64_t s) { now += s, ms += s * 1000; };
    const auto answer = [&](const std::string& body, long http = 200) {
        SiteShare::Apply(list, share.Take(list, http, body, now, ms, said), now, said);
    };
    const auto ok = [](int64_t t) { return "status=ok\nserver_time=" + std::to_string(t) + "\n"; };

    // Nothing leaves until the player says so.
    for (int i = 0; i < 100; ++i, pass(60)) CHECK(!tick());
    CHECK(share.state() == SiteShare::State::kOff);

    list.Run("share on", now);
    auto body = tick();
    CHECK(body && !tick());
    CHECK(body->find("\nstart=1\n") != std::string::npos && body->find("\nadd=name\nsee=friends\njoin=friends\ndoing=1\nseen=0\n") != std::string::npos);
    CHECK(body->find("f\t" + List::Hex(bo) + "\t15\t2\t1797000000\tAudi R8\tBo\n") != std::string::npos);
    CHECK(body->find("b\t" + List::Hex(cy)) != std::string::npos && body->find("i\t" + List::Hex(di)) != std::string::npos);
    CHECK(body->find(List::Hex(ed)) == std::string::npos);  // players met are not told
    {
        uint8_t sig[64];
        for (size_t i = 0; i < 64; ++i) sig[i] = uint8_t(std::stoi(body->substr(4 + i * 2, 2), nullptr, 16));
        const std::string payload = body->substr(4 + 128 + 1);
        CHECK(id::CheckSignature(sig, keys.pub, "LRID-site-friends-v1|larecomp.com|" + payload));
        CHECK(!id::CheckSignature(sig, keys.pub, "LRID-site-friends-v1|other.com|" + payload));
    }
    answer(ok(now));
    CHECK(share.state() == SiteShare::State::kShared && !list.site_start);
    CHECK(!tick());
    pass(16);
    body = tick();  // start=1 is over, and says so
    CHECK(body && body->find("\nstart=0\n") != std::string::npos);
    answer(ok(now));
    pass(30);
    CHECK(!tick());
    pass(30);
    CHECK(tick());
    answer(ok(now));
    pass(5);
    list.Run("block Bo", now);
    CHECK(!tick());
    pass(10);
    CHECK(tick());  // a change does not wait for the minute

    // Changes from the website: each once, in order, and only where they fit.
    const auto wish = [&](int64_t n, const std::string& verb, const std::string& target, const std::string& value = "") {
        return "w\t" + std::to_string(start * 1000000 + n) + "\t" + verb + "\t" + target + "\t" + value + "\n";
    };
    answer(ok(now) + wish(1, "unblock", List::Hex(cy)) + wish(2, "accept", List::Hex(di)));
    CHECK(!list.contacts.count(cy) && list.contacts.at(di).kind == Kind::kFriend);
    CHECK(said.size() == 2 && said[0] == "Cy unblocked." && said[1] == "Di is now a friend.");
    CHECK(list.site_done == start * 1000000 + 2 && list.dirty && list.sync_now);
    said.clear();
    list.Act("remove", di, now);
    pass(16);
    CHECK(tick());
    answer(ok(now) + wish(1, "unblock", List::Hex(cy)) + wish(2, "accept", List::Hex(di)));
    CHECK(!list.contacts.count(di) && said.empty());  // sent again: done already

    int n = 10;
    const auto one = [&](const std::string& verb, const std::string& target, const std::string& value = "") {
        pass(61);
        CHECK(tick());
        said.clear();
        answer(ok(now) + wish(++n, verb, target, value));
        CHECK(list.site_done == start * 1000000 + n);
        return said.size();
    };
    // Blocked by the player: the website cannot ask, accept or befriend.
    CHECK(list.contacts.at(bo).kind == Kind::kBlocked);
    for (const char* verb : {"add", "accept", "decline", "remove", "fav", "block"}) CHECK(!one(verb, List::Hex(bo), "Bo"));
    CHECK(list.contacts.at(bo).kind == Kind::kBlocked);
    // Verbs there are none of, other people's ids, junk.
    list.live.clear();
    list.contacts[di] = {Kind::kFriend, "Di", false, 1, 0};
    list.live[di] = {"Di", uint16_t(kMutual | kOnline | kRoomOpen), Activity::kUnknown, ""};
    for (const char* verb : {"join", "invite", "share", "visibility", "favorite", "list", "", "friend"}) CHECK(!one(verb, List::Hex(di)));
    CHECK(!one("add", List::Hex(list.self), "Me") && !one("add", "zz") && !one("add", List::Hex(ed).substr(1)));
    CHECK(!one("set", "share", "off") && !one("set", "add", "everyone") && !one("set", "see", "1") && !one("addcode", "short"));
    CHECK(list.share_site && list.contacts.size() == 2);
    // A player the list never met is asked, never made a friend; the name is only text.
    CHECK(one("add", List::Hex(ed), "Ed") == 1 && list.contacts.at(ed).kind == Kind::kPendingOut && list.contacts.at(ed).nick == "Ed");
    CHECK(one("remove", List::Hex(ed)) == 1 && !list.contacts.count(ed));
    CHECK(one("accept", List::Hex(ed), "Ed") == 1 && list.contacts.at(ed).kind == Kind::kPendingOut);
    CHECK(one("fav", List::Hex(di)) == 1 && list.contacts.at(di).favorite && !one("fav", List::Hex(di)));
    CHECK(one("unfav", List::Hex(di)) == 1 && !list.contacts.at(di).favorite);
    CHECK(one("addcode", "ABCDEFGH23") == 1 && list.codes.count("ABCDEFGH23"));
    const uint32_t epoch = list.code_epoch;
    CHECK(one("set", "add", "code") == 1 && list.code_only && list.code_epoch != epoch && !one("set", "add", "code"));
    CHECK(one("set", "add", "nobody") == 1 && !list.inbox_open);
    CHECK(one("set", "see", "nobody") == 1 && list.visibility == Visibility::kOffline);
    CHECK(one("set", "join", "invite") == 1 && list.policy == JoinPolicy::kInviteOnly);
    CHECK(one("set", "doing", "0") == 1 && !list.show_presence && one("set", "seen", "1") == 1 && list.show_last_seen);
    CHECK(one("newcode", "newcode") == 1);
    // Many at once are one line on screen.
    pass(61);
    tick();
    said.clear();
    std::string many = ok(now);
    for (int i = 0; i < 50; ++i) {
        Id x;
        x.fill(uint8_t(100 + i));
        many += wish(++n, "decline", List::Hex(x), "X");
    }
    answer(many);
    CHECK(said.size() == 1 && said[0] == "50 changes to your friends." && list.Count(Kind::kDeclined) == 50);
    pass(61);
    tick();
    for (const std::string& bad : {many + wish(++n, "fav", "x"), ok(now) + "w\t5\tfav\n", ok(now) + wish(n + 9, "remove", List::Hex(di)) + wish(n + 9, "remove", List::Hex(di)),
                                   ok(now) + wish(n + 9, "remove", List::Hex(di), "a\x01"), ok(now) + "w\t-5\tremove\t" + List::Hex(di) + "\t\n",
                                   std::string("<html>\tstatus=ok")}) {
        const int64_t done = list.site_done;
        answer(bad);
        CHECK(list.site_done == done && list.contacts.count(di));
        pass(1000);
        CHECK(tick());
    }
    // A number from the future would end all later changes.
    {
        const int64_t done = list.site_done;
        answer(ok(now) + "w\t9000000000000000\tremove\t" + List::Hex(di) + "\t\n");
        CHECK(list.site_done == done && list.contacts.count(di));
    }

    // The clock of this PC is wrong: the website's counts, and time still only grows.
    pass(61);
    tick();
    answer("status=bad_clock\nserver_time=" + std::to_string(now - 90000) + "\n", 400);
    pass(1);
    body = tick();
    CHECK(body.has_value());
    const auto time_of = [](const std::string& b) { return std::atoll(b.c_str() + b.find("\ntime=") + 6); };
    const int64_t sent = time_of(*body);
    answer(ok(now - 90000));
    CHECK(share.state() == SiteShare::State::kShared);
    pass(61);
    body = tick();
    CHECK(body && time_of(*body) > sent);

    // No answer, or trouble: less and less often.
    int asked = 0;
    answer("", 0);
    CHECK(share.state() == SiteShare::State::kNoAnswer);
    for (int i = 0; i < 7200; ++i, pass(1))
        if (tick()) ++asked, answer("busy", 429);
    CHECK(asked >= 8 && asked <= 14);

    // Turned off while an answer is on its way: its changes are left alone, and the website is told until it hears.
    pass(1000);
    CHECK(tick());
    list.Run("share off", now);
    CHECK(!tick());
    answer(ok(now) + wish(n + 20, "remove", List::Hex(di)));
    CHECK(list.contacts.count(di) && list.site_stop && !list.share_site);
    body = tick();
    CHECK(body && body->find("op=stop\n") != std::string::npos && body->find("Di") == std::string::npos);
    answer("", 0);
    CHECK(list.site_stop && !tick());
    pass(61);
    CHECK(tick());
    answer(ok(now));
    CHECK(!list.site_stop && share.state() == SiteShare::State::kOff);
    pass(10000);
    CHECK(!tick());

    // Stopped on the website: off here too, and said.
    list.Run("share on", now);
    body = tick();
    CHECK(body && body->find("\nstart=1\n") != std::string::npos);
    answer(ok(now));
    pass(61);
    tick();
    said.clear();
    answer("status=stopped\nserver_time=" + std::to_string(now) + "\n");
    CHECK(!list.share_site && !list.site_stop && said.size() == 1 && share.state() == SiteShare::State::kStopped);
    pass(10000);
    CHECK(!tick());
    list.Run("share on", now);
    CHECK(tick());
    answer("status=not_registered\n");
    CHECK(share.state() == SiteShare::State::kNotRegistered && list.share_site);
    pass(61);
    CHECK(tick());
    answer("", 404);
    CHECK(share.state() == SiteShare::State::kNotThere);
}

}  // namespace

int main() {
    {
        InviteJoin join;
        join.Accept(0x01020304);
        std::array<uint8_t, 76> request{};
        std::memcpy(request.data() + 8, "\1\2\3\5", 4);
        std::memcpy(request.data() + 18, "ABCDEF", 6);
        join.Prepare(request.data());
        CHECK(!request[68]);
        request[11] = 4;
        join.Prepare(request.data());
        auto confirmation = request;
        CHECK(!std::memcmp(confirmation.data() + 68, "ABCDEF", 6));
        // Decline, then open an unrelated request for the same host.
        confirmation = {};
        std::memset(request.data() + 68, 0, 6);
        join.Prepare(request.data());
        CHECK(!request[68]);
        join.Accept(0x01020304);
        request[68] = 9;
        join.Prepare(request.data());
        CHECK(request[68] == 9);
    }
    {
        std::vector<uint8_t> rgba(192 * 192 * 4, 255);
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 0;
        rgba[3] = 128;
        auto picture = MakePicture(rgba, 192, 192);
        CHECK(PictureFits(4096, 4096) && !PictureFits(4097, 4096));
        CHECK(!PictureFits(0, 1) && !PictureFits(1, 8193) && !PictureFits(INT32_MAX, INT32_MAX));
        std::vector<uint8_t> file;
        std::istringstream short_file("abc");
        CHECK(!ReadPicture(short_file, 16777217, file) && file.empty());
        CHECK(!ReadPicture(short_file, 4, file));
        auto path = std::filesystem::temp_directory_path() / "larecomp_friends_picture_test.bin";
        CHECK(SavePicture(path, picture.rgb565));
        CHECK(std::filesystem::file_size(path) == kPictureBytes);
        CHECK(!SavePicture(path / "missing", picture.rgb565));
        CHECK(SavePicture(path, {}) && !std::filesystem::exists(path));
        CHECK(picture.rgb565.size() == 96 * 96 * 2);
        CHECK(picture.rgb565[0] == 4 && picture.rgb565[1] == 33);
        CHECK(std::all_of(picture.rgb565.begin() + 2, picture.rgb565.end(), [](auto v) { return !v; }));
    }
    {
        PictureCache<int> cache;
        int retired = 0;
        auto first = std::make_shared<int>(0);
        std::vector<std::shared_ptr<int>> pictures;
        for (int frame = 1; frame <= 100; ++frame) {
            cache.Use(first, frame) = std::make_unique<int>(0);
            for (int n = 1; n <= 12; ++n)
                cache.Use(pictures.emplace_back(std::make_shared<int>(n)), frame) = std::make_unique<int>(frame);
            cache.Trim(frame, [&](auto icon) {
                CHECK(*icon && *icon < frame);
                ++retired;
            });
        }
        CHECK(retired == 99 * 12 - 8);
        pictures.clear();
        cache.Trim(101, [&](auto) { ++retired; });
        CHECK(retired == 1200);
    }
    World w;
    Player ana, bob, eve;
    w.Join(ana, "Ana", 1, 10, 0);
    w.Join(bob, "Bob", 2, 20, 0x0A000014);
    w.Join(eve, "Eve", 3, 30, 0);
    w.Round();

    // Strangers in other rooms know nothing of each other.
    CHECK(ana.list.live.empty());
    CHECK(ana.list.my_code.size() == kCodeChars);

    // Add by code, accept, both friends.
    ana.list.Run("add " + bob.list.my_code, w.now);
    w.Round();
    CHECK(Flags(bob, ana) & kIncoming);
    CHECK(!(Flags(ana, bob) & kOnline));  // nothing before he accepts
    bob.list.Run("accept ana", w.now);
    w.Round();
    w.Round();
    CHECK(IsFriend(ana, bob));
    CHECK(IsFriend(bob, ana));
    CHECK(Flags(ana, bob) & kOnline);
    CHECK(Flags(ana, bob) & kRoomOpen);
    CHECK(!(Flags(eve, bob) & (kOnline | kRoomOpen)));

    // Join gives the host's address to a friend and to nobody else.
    CHECK(w.Do(ana, "join bob").host_vip == bob.member.host_vip);
    {
        ActionBody a{};
        a.seq = 1;
        a.op = static_cast<uint8_t>(Op::kJoin);
        std::memcpy(a.id, bob.id.data(), kIdSize);
        ReplyBody r{};
        CHECK(w.service.Action(eve.id, reinterpret_cast<const uint8_t*>(&a), sizeof(a), w.Online(), w.now, r));
        CHECK(!r.ok && !r.host_vip);
    }

    // Invite only: no join before an invite.
    bob.list.Run("join_policy invite", w.now);
    w.Round();
    CHECK(!(Flags(ana, bob) & kRoomOpen));
    CHECK(!w.Do(ana, "join bob").ok);
    CHECK(w.Do(bob, "invite ana").ok);
    w.Round();
    CHECK(Flags(ana, bob) & kInvited);
    CHECK(w.Do(ana, "join bob").ok);
    bob.list.Run("join_policy friends", w.now);

    // Hidden: looks the same as away.
    CHECK(ana.list.CanRead(bob.id));
    bob.list.Run("visibility offline", w.now);
    CHECK(bob.list.sync_now && !bob.list.CanUpload());
    w.Round();
    CHECK(!(Flags(ana, bob) & (kOnline | kMutual)));
    CHECK(!w.Do(ana, "join bob").ok);
    bob.list.Run("visibility online", w.now);

    // Block: no request, no code, and the sender cannot tell.
    w.Round();
    CHECK(ana.list.CanRead(bob.id));
    CHECK(bob.list.CanUpload());
    auto stale = w.service.State(bob.id, w.Online(), w.now);
    bob.list.Run("block ana", w.now);
    CHECK(bob.list.sync_now && !bob.list.CanUpload() && !bob.list.CanRead(ana.id));
    bob.list.BuildSync(++bob.seq);
    for (auto& body : stale) bob.list.TakeState(body.data(), body.size(), w.now);
    CHECK(!bob.list.CanUpload());
    w.Round();
    CHECK(!(Flags(ana, bob) & kOnline));
    CHECK(!ana.list.CanRead(bob.id) && bob.list.CanUpload());
    CHECK(w.Do(ana, "invite bob").ok == 1);
    ana.list.Run("remove bob", w.now);
    CHECK(ana.list.sync_now && !ana.list.CanUpload());
    ana.list.Run("add " + bob.list.my_code, w.now);
    w.Round();
    CHECK(!(Flags(bob, ana) & kIncoming));
    CHECK(ana.list.codes.size() == 1);
    CHECK(!ana.list.contacts.count(bob.id));

    // A new code kills the old one.
    const std::string old = eve.list.my_code;
    eve.list.Run("newcode", w.now);
    w.Round();
    CHECK(eve.list.my_code != old);
    ana.list.codes.clear();
    ana.list.Run("add " + old, w.now);
    w.Round();
    CHECK(!ana.list.contacts.count(eve.id));

    // Same room: listed as recent, addable by name.
    eve.member.room = ana.member.room;
    w.Round();
    CHECK(ana.list.recents.count(eve.id) == 1);
    ana.list.Run("add Eve", w.now);
    w.Round();
    CHECK(Flags(eve, ana) & kIncoming);

    // A guest in the room is a recent player nobody can add.
    {
        Member guest;
        guest.id.fill(77);
        guest.nick = "Visitor";
        guest.room = ana.member.room;
        guest.guest = true;
        std::vector<Member> online = w.Online();
        online.push_back(guest);
        for (const auto& body : ana.list.BuildSync(++ana.seq)) w.service.Sync(ana.id, body.data(), body.size(), w.now);
        for (const auto& body : w.service.State(ana.id, online, w.now)) ana.list.TakeState(body.data(), body.size(), w.now);
        CHECK(ana.list.recents.count(guest.id) && ana.list.recents.at(guest.id).guest);
        CHECK(ana.list.Act("add", guest.id, w.now).reply.find("guest") != std::string::npos);
        CHECK(!ana.list.contacts.count(guest.id));
    }

    // Presence reaches a friend, unless switched off; an old sync is refused.
    {
        Player cid, dee;
        World v;
        v.Join(cid, "Cid", 41, 1, 0);
        v.Join(dee, "Dee", 42, 2, 0);
        cid.list.contacts[dee.id] = {Kind::kFriend, "Dee", false, 0, 0};
        dee.list.contacts[cid.id] = {Kind::kFriend, "Cid", false, 0, 0};
        dee.list.activity = Activity::kRace;
        dee.list.car = "Nissan GT-R";
        v.Round();
        CHECK(cid.list.live.at(dee.id).activity == Activity::kRace);
        CHECK(cid.list.live.at(dee.id).car == "Nissan GT-R");
        dee.list.Run("presence off", v.now);
        v.Round();
        CHECK(cid.list.live.at(dee.id).activity == Activity::kUnknown);
        CHECK(cid.list.live.at(dee.id).car.empty());
        const auto old = dee.list.BuildSync(1);
        CHECK(!v.service.Sync(dee.id, old[0].data(), old[0].size(), v.now));
    }

    // Signed by the key that is the id, and by no other.
    {
        uint8_t seed[32] = {5}, secret[64], pub[32];
        crypto_eddsa_key_pair(secret, pub, seed);
        std::vector<uint8_t> body = {1, 2, 3};
        SignBody(kSync, body, secret);
        CHECK(body.size() == 3 + kSigSize);
        CHECK(CheckBody(kSync, body.data(), body.size(), pub));
        CHECK(!CheckBody(kAction, body.data(), body.size(), pub));
        body[0] ^= 1;
        CHECK(!CheckBody(kSync, body.data(), body.size(), pub));
    }

    // Requests are limited per key.
    {
        Service s;
        List list;
        Id me{};
        me.fill(9);
        for (uint8_t i = 0; i < 20; ++i) {
            Id other{};
            other.fill(static_cast<uint8_t>(100 + i));
            list.contacts[other] = {Kind::kPendingOut, "x", false, 0, 0};
        }
        std::vector<Member> online;
        Member mine;
        mine.id = me;
        online.push_back(mine);
        std::vector<Id> others;
        for (const auto& [id, c] : list.contacts) {
            List quiet;
            for (const auto& body : quiet.BuildSync(1)) s.Sync(id, body.data(), body.size(), 1);
            Member m;
            m.id = id;
            online.push_back(m);
            others.push_back(id);
        }
        for (const auto& body : list.BuildSync(1)) s.Sync(me, body.data(), body.size(), 1);
        int got = 0;
        for (const Id& id : others)
            for (const auto& body : s.State(id, online, 1)) got += body[offsetof(StateHead, count)] != 0;
        CHECK(got == Service::kRequestsPerHour);
    }

    // The card: only a mutual friend reads it, and links never travel.
    {
        World cards;
        Player a, b, c;
        cards.Join(a, "ana", 1, 1, 0);
        cards.Join(b, "bob", 2, 2, 0);
        cards.Join(c, "cid", 3, 3, 0);
        a.list.contacts[b.id] = {Kind::kFriend, "bob"};
        b.list.contacts[a.id] = {Kind::kFriend, "ana"};
        c.list.contacts[a.id] = {Kind::kFriend, "ana"};  // one side only
        cards.Round();
        const auto set = [&](Player& p, const char* about, uint32_t seq) {
            ProfileBody body{};
            body.seq = seq;
            std::snprintf(body.about, sizeof(body.about), "%s", about);
            std::snprintf(body.car, sizeof(body.car), "GT-R");
            return cards.service.SetProfile(p.id, reinterpret_cast<const uint8_t*>(&body), sizeof(body));
        };
        const auto get = [&](Player& from, Player& of) {
            ProfileGetBody body{};
            std::memcpy(body.id, of.id.data(), kIdSize);
            ProfileData out{};
            cards.service.Profile(from.id, reinterpret_cast<const uint8_t*>(&body), sizeof(body), cards.Online(),
                                  cards.now, out);
            return out;
        };
        CHECK(set(a, "night races", 5));
        CHECK(!set(a, "older", 4));
        CHECK(get(b, a).known && std::string(get(b, a).about) == "night races");
        CHECK(std::string(get(b, a).car) == "GT-R");
        CHECK(!get(c, a).known && !get(c, a).about[0]);
        CHECK(set(a, "go to http://x.y", 6));
        CHECK(get(b, a).known && !get(b, a).about[0]);
        CHECK(CleanText("a\x01\nb\xC3\xA9\xC3", 140) == "ab\xC3\xA9");
        CHECK(CleanText("abc\xC3\xA9", 4) == "abc");
        // The picture: shown once every part is in, to the same people as the card.
        std::vector<uint8_t> photo(kPictureBytes);
        for (size_t i = 0; i < photo.size(); ++i) photo[i] = uint8_t(i * 7);
        const uint32_t hash = PictureHash(photo.data(), photo.size());
        const auto put = [&](uint16_t part) {
            PictureSet body{};
            body.hash = hash;
            body.part = part;
            body.parts = kPictureParts;
            std::memcpy(body.data, photo.data() + part * kPictureChunk, kPictureChunk);
            return cards.service.SetPicture(a.id, reinterpret_cast<const uint8_t*>(&body), sizeof(body));
        };
        const auto picture = [&](Player& from, uint32_t have) {
            PictureGet body{};
            std::memcpy(body.id, a.id.data(), kIdSize);
            body.have = have;
            return cards.service.Picture(from.id, reinterpret_cast<const uint8_t*>(&body), sizeof(body),
                                         cards.Online(), cards.now);
        };
        for (uint16_t i = 0; i + 1 < kPictureParts; ++i) CHECK(put(i));
        CHECK(picture(b, 0).empty());
        CHECK(put(kPictureParts - 1));
        const auto got = picture(b, 0);
        CHECK(got.size() == kPictureParts);
        std::vector<uint8_t> back(kPictureBytes);
        for (const PictureData& d : got) std::memcpy(back.data() + d.part * kPictureChunk, d.data, kPictureChunk);
        CHECK(back == photo);
        CHECK(picture(b, hash).empty());
        CHECK(picture(c, 0).empty());
        PictureSet none{};
        CHECK(cards.service.SetPicture(a.id, reinterpret_cast<const uint8_t*>(&none), sizeof(none)));
        CHECK(picture(b, hash).size() == 1 && picture(b, hash)[0].parts == 0);
        a.list.about = "night races";
        a.list.favorite_car = "GT-R";
        a.list.show_pictures = false;
        const auto kept = std::filesystem::temp_directory_path() / "larecomp_friends_card.v1";
        CHECK(a.list.Save(kept));
        List again;
        again.Load(kept);
        CHECK(again.about == "night races" && again.favorite_car == "GT-R" && !again.show_pictures);
        std::filesystem::remove(kept);
    }

    // Garbage is refused.
    const uint8_t junk[64] = {0xFF};
    CHECK(!w.service.Sync(eve.id, junk, sizeof(junk), w.now));
    ReplyBody r{};
    CHECK(!w.service.Action(eve.id, junk, 3, w.Online(), w.now, r));
    CHECK(ana.list.TakeState(junk, sizeof(junk), w.now).empty());

    // The file comes back as it was written.
    const auto file = std::filesystem::temp_directory_path() / "larecomp_friends_test.v1";
    bob.list.contacts[eve.id] = {Kind::kFriend, "Name With Space", true, 5, 6};
    CHECK(bob.list.Save(file));
    CHECK(bob.list.Save(file));  // replaces
    List loaded;
    loaded.Load(file);
    CHECK(loaded.contacts.size() == bob.list.contacts.size());
    CHECK(loaded.contacts[eve.id].nick == "Name With Space" && loaded.contacts[eve.id].favorite);
    CHECK(loaded.code_epoch == bob.list.code_epoch);
    std::filesystem::remove(file);

    // A list made on Windows (CRLF line ends) loads on a system that stores them as LF.
    {
        CHECK(bob.list.Save(file));
        std::ifstream raw(file, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(raw)), std::istreambuf_iterator<char>());
        raw.close();
        CHECK(text.find('\n') != std::string::npos);
        std::string crlf;
        for (const char c : text) {
            if (c == '\r') continue;
            if (c == '\n') crlf += '\r';
            crlf += c;
        }
        { std::ofstream out(file, std::ios::binary | std::ios::trunc); out << crlf; }
        List from_crlf;
        from_crlf.Load(file);
        CHECK(from_crlf.contacts.size() == bob.list.contacts.size());
        CHECK(from_crlf.contacts[eve.id].nick == "Name With Space" && from_crlf.contacts[eve.id].favorite);
        CHECK(from_crlf.code_epoch == bob.list.code_epoch);
        const auto write_header = [&](const std::string& header) {
            std::string text = crlf;
            const std::string first = "friends 1\r\n";
            CHECK(text.rfind(first, 0) == 0);
            text.replace(0, first.size(), header);
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << text;
        };
        // Another list version is refused even with a full list behind it.
        write_header("friends 2\r\n");
        List wrong_version;
        wrong_version.Load(file);
        CHECK(wrong_version.contacts.empty());
        // Only one trailing carriage return is allowed; extra text is refused.
        for (const char* bad : {"friends 1 junk\r\n", "friends\r\n", "friends 1x\r\n", " friends 1\r\n"}) {
            write_header(bad);
            List refused;
            refused.Load(file);
            CHECK(refused.contacts.empty());
        }
        { std::ofstream out(file, std::ios::binary | std::ios::trunc); }
        List empty_file;
        empty_file.Load(file);
        CHECK(empty_file.contacts.empty());
        std::filesystem::remove(file);
    }

    // A player met earlier, and gone since, is asked or blocked by name: the list keeps the name.
    {
        const auto id = [](uint8_t key) {
            Id i;
            i.fill(key);
            return i;
        };
        List list;
        list.recents[id(1)] = {"ValleyVic", 1000, false};
        list.recents[id(2)] = {"RammerJammer", 1000, false};
        list.recents[id(3)] = {"SunsetSam", 1000, false};
        CHECK(list.Act("add", id(1), 2000).reply == "Request sent to ValleyVic");
        list.Run("block RammerJammer", 2000);
        list.Run("add SunsetSam", 2000);
        CHECK(list.contacts[id(1)].nick == "ValleyVic");
        CHECK(list.contacts[id(2)].nick == "RammerJammer" && list.contacts[id(2)].kind == Kind::kBlocked);
        list.Run("remove SunsetSam", 2000);
        CHECK(!list.contacts.count(id(3)));

        // A list saved with the names already lost takes back the ones the recent players still have.
        list.contacts[id(1)].nick.clear();
        list.contacts[id(4)] = {Kind::kPendingOut, "", false, 1000, 0};
        CHECK(list.Save(file));
        List healed;
        healed.Load(file);
        CHECK(healed.contacts[id(1)].nick == "ValleyVic");
        CHECK(healed.contacts[id(4)].nick == "Player");
        CHECK(healed.dirty);  // the file gets the names too
        std::filesystem::remove(file);
    }
    // One without a name gets it when that player is met again, before any answer.
    {
        World met;
        Player asker, other;
        met.Join(asker, "Asker", 31, 500, 0x0A000031);
        met.Join(other, "Other", 32, 500, 0x0A000031);
        asker.list.contacts[other.id] = {Kind::kPendingOut, "Player", false, 1000, 0};
        met.Round();
        CHECK(asker.list.contacts[other.id].kind == Kind::kPendingOut);
        CHECK(asker.list.contacts[other.id].nick == "Other");
    }

    // Friends on two linked relays. A game that can move hears of a session on the other one; an older one
    // sees its friend online and nothing more.
    {
        World two;
        Player here, there, old;
        two.Join(here, "Here", 51, 1, 0);
        two.Join(there, "There", 52, 1, 0x0A000034);  // the same numbers, of another relay
        two.Join(old, "Old", 53, 2, 0);
        there.member.relay = 1;
        for (Player* p : {&here, &old}) {
            p->list.contacts[there.id] = {Kind::kFriend, "There", false, 0, 0};
            there.list.contacts[p->id] = {Kind::kFriend, p->member.nick, false, 0, 0};
        }
        here.list.can_move = there.list.can_move = true;
        two.Round();
        CHECK((Flags(here, there) & (kOnline | kRoomOpen | kElsewhere)) == (kOnline | kRoomOpen | kElsewhere));
        CHECK(!(Flags(here, there) & kInMyRoom));
        CHECK(Flags(old, there) & kOnline);
        CHECK(!(Flags(old, there) & (kRoomOpen | kElsewhere | kInvited)));
        // The join is never answered across: the player moves there first.
        CHECK(!two.Do(here, "join there").ok);
        CHECK(!two.Do(old, "join there").ok);

        // Invite only: the invite reaches a game that can move, and holds once it has moved.
        there.list.policy = JoinPolicy::kInviteOnly;
        there.list.sync_now = true;
        two.Round();
        CHECK(!(Flags(here, there) & kRoomOpen));
        CHECK(two.Do(there, "invite here").ok == 1);
        two.Round();
        CHECK((Flags(here, there) & (kInvited | kRoomOpen)) == (kInvited | kRoomOpen));
        here.member.relay = 1;
        here.member.room = 7;
        two.Round();
        CHECK((Flags(here, there) & (kInvited | kRoomOpen)) == (kInvited | kRoomOpen));
        CHECK(!(Flags(here, there) & kElsewhere));
        const ReplyBody joined = two.Do(here, "join there");
        CHECK(joined.ok && joined.host_vip == there.member.host_vip);
    }
    {
        World two;
        Player host, mover, old;
        two.Join(host, "Host", 61, 1, 0x0A00003D);
        two.Join(mover, "Mover", 62, 2, 0);
        two.Join(old, "Old", 63, 3, 0);
        mover.member.relay = old.member.relay = 1;
        for (Player* p : {&mover, &old}) {
            p->list.contacts[host.id] = {Kind::kFriend, "Host", false, 0, 0};
            host.list.contacts[p->id] = {Kind::kFriend, p->member.nick, false, 0, 0};
        }
        mover.list.can_move = true;
        two.Round();
        // An invite across goes only to a game that can act on it.
        CHECK(two.Do(host, "invite mover").ok == 1);
        CHECK(two.Do(host, "invite old").ok == 1);
        two.Round();
        CHECK(Flags(mover, host) & kInvited);
        CHECK(!(Flags(old, host) & (kInvited | kRoomOpen)));
        // A full room is not offered.
        host.member.room_full = true;
        two.Round();
        CHECK(!(Flags(mover, host) & kRoomOpen));
    }

    // After a change of server the list is empty, so everything about everybody is reported again.
    CHECK(ReportedAgainAfterAMove(Event::Type::kOnline) && ReportedAgainAfterAMove(Event::Type::kInvite) &&
          ReportedAgainAfterAMove(Event::Type::kRequest));
    CHECK(!ReportedAgainAfterAMove(Event::Type::kAccepted));

    // The way to a friend on the other server, step by step.
    {
        using V = Visit;
        V::Facts f;
        f.online = true;
        const auto at_look = [&](V& v, int64_t& now) {
            CHECK(v.Start("Bo", now, f).act == V::Do::kAsk);
            V::Facts fine = f;
            fine.reach = V::Reach::kFine;
            const V::Out move = v.Tick(now += 500, fine);
            CHECK(move.act == V::Do::kMove && move.say == "Moving to Bo's server...");
            v.Moved(true);
            V::Facts moving = f;
            moving.pending = true;
            CHECK(v.Tick(now += 500, moving).act == V::Do::kNothing);
            V::Facts there = f;
            there.on_target = true;
            CHECK(v.Tick(now += 500, there).act == V::Do::kLook);
        };
        V::Facts shown = f;
        shown.on_target = shown.heard = true;
        shown.flags = kMutual | kOnline | kRoomOpen;
        {
            V v;
            int64_t now = 1000;
            at_look(v, now);
            // Still shown as elsewhere: the server has not yet heard the player here.
            V::Facts early = shown;
            early.flags |= kElsewhere;
            CHECK(v.Tick(now += 1000, early).act == V::Do::kNothing);
            CHECK(v.Tick(now += V::kLookEveryMs, early).act == V::Do::kLook);
            CHECK(v.Tick(now += 500, shown).act == V::Do::kJoin);
            const V::Out done = v.Joined(true, now += 500);
            CHECK(done.act == V::Do::kNothing && done.say.empty() && v.step() == V::Step::kEntering);
            // The game's session is up: the visit is over and the player stays.
            V::Facts in = shown;
            in.session_up = true;
            CHECK(v.Tick(now += 5000, in).act == V::Do::kNothing && !v.Busy());
        }
        {
            // At the game's box for as long as they like; declined there, or failed after it, they go back without a word.
            V v;
            int64_t now = 1000;
            at_look(v, now);
            CHECK(v.Tick(now += 500, shown).act == V::Do::kJoin);
            v.Joined(true, now += 500);
            V::Facts asked = shown;
            asked.box = true;
            CHECK(v.Tick(now += V::kEnterMs * 4, asked).act == V::Do::kNothing);
            CHECK(v.Tick(now += V::kEnterMs - 1, shown).act == V::Do::kNothing);
            const V::Out out = v.Tick(now += 1, shown);
            CHECK(out.act == V::Do::kReturn && out.say.empty());
            v.Moved(true);
            CHECK(v.Tick(now += 500, f).act == V::Do::kNothing && !v.Busy());
        }
        {
            // Asking to join again while the box's answer is still awaited starts over.
            V v;
            int64_t now = 1000;
            at_look(v, now);
            v.Tick(now += 500, shown);
            v.Joined(true, now += 500);
            CHECK(v.Start("Cy", now += 500, f).act == V::Do::kAsk && v.step() == V::Step::kAsking);
        }
        // Each way it fails has one sentence, and after a move the player goes back.
        const auto back = [&](V& v, int64_t& now, const V::Out& out, const std::string& say) {
            CHECK(out.act == V::Do::kReturn && out.say == say);
            v.Moved(false);
            CHECK(v.Tick(now += 500, f).act == V::Do::kReturn);
            v.Moved(true);
            CHECK(v.Tick(now += 500, f).act == V::Do::kNothing && !v.Busy());
        };
        {
            V v;
            int64_t now = 1000;
            at_look(v, now);
            V::Facts gone = shown;
            gone.flags = 0;
            back(v, now, v.Tick(now += V::kLookMs, gone), "Bo is no longer there.");
        }
        {
            V v;
            int64_t now = 1000;
            at_look(v, now);
            V::Facts full = shown;
            full.flags = kMutual | kOnline;
            back(v, now, v.Tick(now += V::kLookMs, full), "Bo's room can't be joined now.");
        }
        {
            V v;
            int64_t now = 1000;
            at_look(v, now);
            V::Facts mute = f;
            mute.on_target = true;
            back(v, now, v.Tick(now += V::kLookMs, mute), "Could not sign in on Bo's server.");
        }
        {
            V v;
            int64_t now = 1000;
            at_look(v, now);
            CHECK(v.Tick(now += 500, shown).act == V::Do::kJoin);
            back(v, now, v.Joined(false, now += 500), "Bo's room can't be joined now.");
        }
        {
            V v;
            int64_t now = 1000;
            at_look(v, now);
            CHECK(v.Tick(now += 500, shown).act == V::Do::kJoin);
            back(v, now, v.Tick(now += V::kJoinMs, shown), "Bo's room can't be joined now.");
        }
        // Refused before anything moves.
        const std::pair<V::Reach, const char*> refusals[] = {
            {V::Reach::kDown, "Bo's server is not answering."},
            {V::Reach::kFull, "Bo's server is full."},
            {V::Reach::kOtherVersion, "Bo's server needs another version of LARecomp. Check for an update."}};
        for (const auto& [reach, say] : refusals) {
            V v;
            v.Start("Bo", 1000, f);
            V::Facts bad = f;
            bad.reach = reach;
            const V::Out out = v.Tick(1500, bad);
            CHECK(out.act == V::Do::kNothing && out.say == say && !v.Busy());
        }
        {
            V v;
            v.Start("Bo", 1000, f);
            CHECK(v.Tick(2000, f).say.empty() && v.Busy());
            CHECK(v.Tick(1000 + V::kAskMs, f).say == "Bo's server is not answering.");
        }
        {
            V v;
            V::Facts busy = f;
            busy.session_up = true;
            const V::Out out = v.Start("Bo", 1000, busy);
            CHECK(out.act == V::Do::kNothing && out.say == "Leave your room first, then join Bo again." && !v.Busy());
        }
        {
            // A server that did not answer the move has been left for the one before already.
            V v;
            int64_t now = 1000;
            v.Start("Bo", now, f);
            V::Facts fine = f;
            fine.reach = V::Reach::kFine;
            v.Tick(now += 500, fine);
            v.Moved(true);
            const V::Out out = v.Tick(now += 3000, f);
            CHECK(out.act == V::Do::kNothing && out.say == "Could not reach Bo's server." && !v.Busy());
        }
        {
            // A change that is never taken gives up; switching online off ends it without a word.
            V v;
            int64_t now = 1000;
            v.Start("Bo", now, f);
            V::Facts fine = f;
            fine.reach = V::Reach::kFine;
            v.Tick(now += 500, fine);
            v.Moved(false);
            CHECK(v.Tick(now += 500, f).act == V::Do::kMove);
            CHECK(v.Tick(now += V::kMoveMs, f).say == "Could not reach Bo's server.");
            V w2;
            w2.Start("Bo", now, f);
            const V::Out off = w2.Tick(now + 100, V::Facts{});
            CHECK(off.act == V::Do::kNothing && off.say.empty() && !w2.Busy());
        }
    }

    CodeOnly();
    OnSite();
    Website();

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

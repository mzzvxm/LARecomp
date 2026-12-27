// Two players and a server, all in this process: a decal goes from one to the other.
//   larecomp_decal_online_test     (exit 0 = passed)

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>

#include "decal_image.h"
#include "decal_online.h"
#include "decal_server.h"

namespace fs = std::filesystem;
using namespace larecomp::decals;

static int g_checks = 0, g_failed = 0;
#define CHECK(x)                                               \
    do {                                                       \
        ++g_checks;                                            \
        if (!(x)) {                                            \
            ++g_failed;                                        \
            std::printf("FAILED line %d: %s\n", __LINE__, #x); \
        }                                                      \
    } while (0)

static int64_t Now() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
template <class F>
static bool Within(int ms, F f) {
    for (const int64_t end = Now() + ms; Now() < end;) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return f();
}

static Bytes Picture(uint8_t seed) {
    Bytes p(kPictureBytes);
    uint32_t v = seed * 2654435761u + 1;
    for (size_t i = 0; i < p.size(); ++i) {
        if (i % 64 == 0) v = v * 1664525 + 1013904223;
        p[i] = uint8_t(v >> 24);
    }
    return p;
}

static net::Request Ask(net::Op op, uint8_t player) {
    net::Request q;
    q.op = op;
    q.token.fill(player);
    return q;
}

// Both directions through the bytes that travel.
static net::Reply Over(net::Store& server, const net::Request& q, uint64_t owner, const char* address = "10.0.0.1") {
    net::Request there;
    if (!net::Decode(net::Encode(q), there)) return {};
    const net::Reply a = server.Handle(there, owner, address, nullptr);
    net::Reply back;
    if (!net::Decode(q.op, net::Encode(q.op, a), back)) return {};
    return back;
}

static void Protocol() {
    net::Request q = Ask(net::Op::kPublish, 7);
    q.name = "a name that is too long";
    q.car.fill(9);
    q.sheet = {{23001, HashBytes("a", 1)}, {23002, HashBytes("b", 1)}};
    const std::vector<uint8_t> wire = net::Encode(q);
    net::Request r;
    CHECK(net::Decode(wire, r) && r.sheet == q.sheet && r.car == q.car && r.token == q.token &&
          r.name == "a name that is ");
    for (size_t n = 0; n < wire.size(); ++n)
        CHECK(!net::Decode(std::vector<uint8_t>(wire.begin(), wire.begin() + n), r));
    std::vector<uint8_t> more = wire;
    more.push_back(0);
    CHECK(!net::Decode(more, r));
    q.sheet = {{23001, {}}, {23001, {}}};
    CHECK(!net::Decode(net::Encode(q), r));
    q.sheet = {{9100, {}}};
    CHECK(!net::Decode(net::Encode(q), r));
    q.sheet.clear();
    CHECK(!net::Decode(net::Encode(q), r));

    net::Request ask = Ask(net::Op::kBlocked, 7);
    ask.hashes = {HashBytes("a", 1), HashBytes("b", 1)};
    const std::vector<uint8_t> list = net::Encode(ask);
    CHECK(net::Decode(list, r) && r.hashes == ask.hashes);
    CHECK(!net::Decode(std::vector<uint8_t>(list.begin(), list.end() - 1), r));
    ask.hashes.resize(net::kMaxAsked + 1);
    CHECK(!net::Decode(net::Encode(ask), r));
}

static void Server(const fs::path& dir) {
    std::string error;
    int64_t clock = 1000 * 24 * 3600;
    net::Store s(dir / "server.sqlite3");
    s.SetClock([&] { return clock; });
    CHECK(s.Open(&error));
    const auto put = [&](const Bytes& picture, uint64_t owner, const char* address = "10.0.0.1") {
        net::Request q = Ask(net::Op::kPut, 1);
        q.hash = HashBytes(picture.data(), picture.size());
        q.packed = PackBlocks(picture.data(), picture.size());
        q.name = "Ana \"1\"\n";
        return Over(s, q, owner, address).status;
    };
    net::Request bad = Ask(net::Op::kPut, 1);
    bad.packed = PackBlocks(Picture(1).data(), kPictureBytes);
    CHECK(Over(s, bad, 1).status == net::Status::kBad);  // not the hash it says
    bad.packed.resize(100);
    CHECK(Over(s, bad, 1).status == net::Status::kBad);

    const Bytes a = Picture(1), b = Picture(2);
    const Hash ha = HashBytes(a.data(), a.size()), hb = HashBytes(b.data(), b.size());
    net::Request pub = Ask(net::Op::kPublish, 1);
    pub.car.fill(1);
    pub.sheet = {{23001, ha}, {23002, hb}};
    pub.flags = net::kSheetNoSaving;
    CHECK(put(a, 1) == net::Status::kOk);
    net::Reply r = Over(s, pub, 1);
    CHECK(r.status == net::Status::kMissing && r.missing == std::vector<Hash>{hb});
    net::Request sheet = Ask(net::Op::kSheet, 2);
    sheet.car = pub.car;
    CHECK(Over(s, sheet, 2).status == net::Status::kNotFound);
    CHECK(put(b, 1) == net::Status::kOk);
    CHECK(Over(s, pub, 1).status == net::Status::kOk);
    r = Over(s, sheet, 2);
    CHECK(r.status == net::Status::kOk && r.sheet == pub.sheet && r.flags == net::kSheetNoSaving);
    // Another player does not get to say what is on that car.
    net::Request steal = pub;
    steal.sheet = {{23001, hb}};
    Over(s, steal, 2);
    CHECK(Over(s, sheet, 2).sheet == pub.sheet);
    // Its owner does.
    Over(s, steal, 1);
    CHECK(Over(s, sheet, 2).sheet == steal.sheet);

    net::Request get = Ask(net::Op::kGet, 2);
    get.hash = ha;
    r = Over(s, get, 2);
    std::vector<uint8_t> back;
    CHECK(r.status == net::Status::kOk &&
          UnpackBlocks(r.packed.data(), r.packed.size(), kPictureBytes, back) && back == a);

    net::Request report = Ask(net::Op::kReport, 2);
    report.hash = ha;
    CHECK(Over(s, report, 2).status == net::Status::kOk);
    CHECK(Over(s, report, 2).status == net::Status::kOk);
    CHECK(s.usage().reported == 1);
    CHECK(s.AdminReports(10).find("\"reports\":1") != std::string::npos);
    CHECK(s.AdminReports(10).find("\"name\":\"Ana 1\",\"no_uploads\":0") != std::string::npos);
    std::vector<uint8_t> shown;
    CHECK(s.AdminPicture(ha, shown) && shown == a);
    std::string detail;
    CHECK(s.AdminBlock(ha, &detail));
    CHECK(!s.AdminPicture(ha, shown));
    CHECK(s.AdminReports(10) == "[]");
    CHECK(Over(s, get, 2).status == net::Status::kRefused);
    CHECK(put(a, 3) == net::Status::kRefused);
    CHECK(Over(s, pub, 1).status == net::Status::kRefused);
    CHECK(s.usage().reported == 0 && s.usage().pictures == 1);
    // A sheet leaves out what is blocked, and is refused when nothing is left.
    CHECK(Over(s, sheet, 2).sheet == steal.sheet);
    CHECK(s.AdminBlock(hb, &detail));
    CHECK(Over(s, sheet, 2).status == net::Status::kRefused);
    net::Request blocked = Ask(net::Op::kBlocked, 2);
    blocked.hashes = {ha, HashBytes("other", 5), hb};
    CHECK(Over(s, blocked, 2).blocked == (std::vector<Hash>{ha, hb}));
    CHECK(s.AdminUnblock(hb, &detail) && put(b, 1) == net::Status::kOk);
    CHECK(s.AdminUnblock(ha, &detail) && !s.AdminUnblock(ha, &detail));

    // No uploads for a day, then for good, then again. The others go on.
    CHECK(s.AdminUploads(1, clock + 24 * 3600, &detail));
    CHECK(put(a, 1) == net::Status::kRefused && Over(s, steal, 1).status == net::Status::kRefused);
    CHECK(put(Picture(30), 4) == net::Status::kOk);
    CHECK(Over(s, sheet, 1).status == net::Status::kOk);  // what the others wear is still seen
    clock += 24 * 3600;
    CHECK(put(Picture(31), 1) == net::Status::kOk);
    CHECK(s.AdminUploads(1, net::Store::kForever, &detail));
    clock += 4000ll * 24 * 3600;
    CHECK(put(Picture(32), 1) == net::Status::kRefused);
    CHECK(s.AdminUploads(1, 0, &detail) && put(Picture(32), 1) == net::Status::kOk);

    net::Store::Limits limits;
    limits.pictures_per_owner_day = 3;
    limits.pictures_per_address_day = 5;
    s.SetLimits(limits);
    for (uint8_t i = 10; i < 13; ++i) CHECK(put(Picture(i), 5, "10.0.0.5") == net::Status::kOk);
    CHECK(put(Picture(13), 5, "10.0.0.5") == net::Status::kBusy);
    CHECK(put(Picture(12), 5, "10.0.0.5") == net::Status::kOk);  // it has that one
    CHECK(put(Picture(14), 6, "10.0.0.5") == net::Status::kOk);
    CHECK(put(Picture(15), 6, "10.0.0.5") == net::Status::kOk);
    CHECK(put(Picture(16), 6, "10.0.0.5") == net::Status::kBusy);
    clock += 2 * 24 * 3600;
    CHECK(put(Picture(13), 5, "10.0.0.5") == net::Status::kOk);

    // Full: the one unused for longest goes, the one just asked for stays.
    clock += 2 * 24 * 3600;
    get.hash = hb;
    CHECK(Over(s, get, 2).status == net::Status::kOk);
    limits.max_bytes = s.usage().bytes;
    s.SetLimits(limits);
    CHECK(put(Picture(20), 7, "10.0.0.7") == net::Status::kOk);
    CHECK(s.usage().bytes <= limits.max_bytes);
    CHECK(Over(s, get, 2).status == net::Status::kOk);
    CHECK(s.SaveNow());
}

struct Player {
    PictureStore own;
    std::mutex mutex;
    std::vector<uint32_t> changed;
    std::atomic<int> gets{0}, sheets{0};
    std::unique_ptr<Online> online;

    Player(const fs::path& dir, net::Store& server, uint8_t id) : own(dir / "own") {
        online = std::make_unique<Online>(
            dir / "cache", own,
            [this, &server, id](const net::Request& in) -> std::optional<net::Reply> {
                net::Request q = in;
                q.token.fill(id);
                gets += q.op == net::Op::kGet;
                sheets += q.op == net::Op::kSheet;
                return Over(server, q, id);
            },
            [this](uint32_t index) {
                std::lock_guard<std::mutex> lock(mutex);
                changed.push_back(index);
            },
            [](bool, const std::string& text) { std::printf("  %s\n", text.c_str()); });
    }
};

static void TwoPlayers(const fs::path& dir) {
    std::string error;
    net::Store server(dir / "room.sqlite3");
    CHECK(server.Open(&error));
    Player ana(dir / "ana", server, 1), bia(dir / "bia", server, 2);
    Online::Options on;
    on.server = "test";
    on.allow_saving = false;
    ana.online->SetOptions(on);
    on.show = Online::Show::kFriends;
    bia.online->SetOptions(on);

    const Bytes one = Picture(50), two = Picture(51);
    Hash h1, h2;
    CHECK(ana.own.Put(one, h1) && ana.own.Put(two, h2));
    Fingerprint car{};
    car.fill(3);
    const uint16_t w1 = uint16_t(FirstWireOf(h1)), w2 = uint16_t(FirstWireOf(h2));

    // The car arrives before what it wears was published.
    const uint32_t i1 = bia.online->Take(car, w1, Now()), i2 = bia.online->Take(car, w2, Now());
    CHECK(IsOnlineIndex(i1) && IsOnlineIndex(i2) && i1 != i2);
    CHECK(bia.online->Take(car, w1, Now()) == i1);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(bia.sheets == 0 && !bia.online->Tex(i1));  // friends only, and nobody said it is one
    bia.online->Friend(i1);
    ana.online->Publish(car, {{w1, h1, true}, {w2, h2, true}});
    CHECK(Within(15000, [&] { return bia.online->Tex(i1) != nullptr; }));
    CHECK(bia.gets == 1);  // the other one was not a friend's, as far as it knows
    bia.online->Friend(i2);
    CHECK(Within(15000, [&] { return bia.online->Tex(i2) != nullptr; }));
    Bytes tex;
    BuildTex(one, tex);
    CHECK(bia.online->Tex(i1) && *bia.online->Tex(i1) == tex);
    CHECK(!bia.online->SavingAllowed(i1));
    CHECK(!bia.own.Has(h1));  // never one of the player's own by itself

    // Sent on, it keeps its number and its picture.
    Outgoing out;
    CHECK(bia.online->Source(i1, out) && out.wire == w1 && out.hash == h1 && out.known);

    // Hidden, then shown again, with nothing downloaded twice.
    const int gets = bia.gets;
    on.show = Online::Show::kNobody;
    bia.online->SetOptions(on);
    CHECK(!bia.online->Tex(i1));
    on.show = Online::Show::kEveryone;
    bia.online->SetOptions(on);
    CHECK(bia.online->Tex(i1) && bia.gets == gets);

    // Not kept: what is worn stays, the rest goes.
    CHECK(bia.online->CacheSize() > 0);
    bia.online->ClearCache();
    CHECK(bia.online->Tex(i1) != nullptr);

    // Reported: gone from every car that wears it, the other pictures stay.
    Fingerprint second{};
    second.fill(4);
    ana.online->Publish(second, {{w1, h1, true}});
    const uint32_t i3 = bia.online->Take(second, w1, Now());
    CHECK(IsOnlineIndex(i3) && i3 != i1);
    CHECK(Within(15000, [&] { return bia.online->Tex(i3) != nullptr; }));
    {
        std::lock_guard<std::mutex> lock(bia.mutex);
        bia.changed.clear();
    }
    CHECK(!bia.online->StateOf(i1).reported);
    bia.online->Report(i1);
    CHECK(!bia.online->Tex(i1) && !bia.online->Tex(i3) && bia.online->Tex(i2));
    CHECK(bia.online->StateOf(i1).reported && !bia.online->StateOf(i1).shown && !bia.online->StateOf(i2).reported);
    {
        std::lock_guard<std::mutex> lock(bia.mutex);
        CHECK(bia.changed.size() == 2);
    }
    CHECK(Within(15000, [&] { return server.usage().reported == 1; }));

    // Blocked while it is worn: gone from the car and from the disk, the others stay.
    std::string detail;
    on.blocked_every_ms = 100;
    bia.online->SetOptions(on);
    CHECK(bia.online->Packed(i2) != nullptr);
    CHECK(server.AdminBlock(h2, &detail));
    CHECK(Within(5000, [&] { return !bia.online->Tex(i2); }));
    CHECK(bia.online->StateOf(i2).blocked && !bia.online->StateOf(i1).blocked && !bia.online->Packed(i2));
    CHECK(Within(2000, [&] { return !PictureStore(dir / "bia" / "cache").Has(h2); }));
    // Allowed again, and sent again by its owner: back on the car.
    CHECK(server.AdminUnblock(h2, &detail));
    CHECK(Within(5000, [&] { return !bia.online->StateOf(i2).blocked; }));
    net::Request again = Ask(net::Op::kPut, 1);
    again.hash = h2;
    again.packed = PackBlocks(two.data(), two.size());
    CHECK(Over(server, again, 1).status == net::Status::kOk);
    CHECK(Within(15000, [&] { return bia.online->Tex(i2) != nullptr; }));

    // Another decal wants a place: worn ones are not taken from.
    Fingerprint crowd{};
    const int64_t now = Now();
    uint32_t blank = 0;
    for (uint32_t i = 0; i < kOnlineCount; ++i) {
        crowd[0] = uint8_t(i);
        crowd[1] = uint8_t(i >> 8);
        crowd[2] = 77;
        const uint32_t index = bia.online->Take(crowd, 23000, now);
        blank += index == kBlankIndex;
        CHECK(index != i1 && index != i2 && index != i3);
    }
    CHECK(blank == 3);
    CHECK(bia.online->Take(car, w1, now) == i1);
    // Gone for a while, its place is free and starts clear.
    crowd[2] = 78;
    const uint32_t late = bia.online->Take(crowd, 23000, now + Online::kGoneMs + 1);
    CHECK(IsOnlineIndex(late) && !bia.online->Tex(late));
    // A number a saved car still shows is not handed out.
    for (uint32_t i = 0; i < kOnlineCount; ++i) bia.online->Alive(kOnlineFirst + i, now + 90000);
    crowd[2] = 79;
    CHECK(bia.online->Take(crowd, 23000, now + 90001) == kBlankIndex);
}

int main() {
    const fs::path dir = fs::temp_directory_path() / ("larecomp_decal_online_test_" + std::to_string(Now()));
    fs::create_directories(dir);
    Protocol();
    Server(dir);
    TwoPlayers(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

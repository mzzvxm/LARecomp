// SPDX-License-Identifier: GPL-3.0-only
// Buying another player's car: who may, when a sale goes through, and that nothing is sold or paid twice.
// No game, no SDK, no network.
#include "car_market.h"

#include <algorithm>
#include <cstdio>
#include <string>

using namespace larecomp;
using market::Answer;
using market::Policy;

static int g_failures = 0;
static void Check(bool ok, const char* what) {
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", what);
}

static vote::Player Player(uint64_t n, uint8_t key = 0) {
    vote::Player p;
    p.who.sid = n;
    p.who.ip = uint32_t(n);
    p.who.nick = "p" + std::to_string(n);
    p.who.has_key = true;
    p.who.key[0] = key ? key : uint8_t(n);
    p.vip = uint32_t(100 + n);
    p.room = 101;
    p.name = "P" + std::to_string(n);
    return p;
}

static std::vector<uint8_t> OfferBytes(Policy policy, uint64_t car, std::vector<uint32_t> friends = {}) {
    market::OfferAsk ask;
    ask.policy = uint8_t(policy), ask.car = car, ask.vehicle = 7, ask.count = uint8_t(friends.size());
    std::vector<uint8_t> out(sizeof(ask) + friends.size() * 4);
    std::memcpy(out.data(), &ask, sizeof(ask));
    if (!friends.empty()) std::memcpy(out.data() + sizeof(ask), friends.data(), friends.size() * 4);
    return out;
}

static market::BuyAsk Want(uint32_t nonce, uint32_t vip, uint64_t car) {
    market::BuyAsk a;
    a.nonce = nonce, a.seller_vip = vip, a.car = car;
    return a;
}
static market::DoneAsk Finish(uint32_t sale, bool bought) {
    market::DoneAsk a;
    a.sale = sale, a.bought = bought;
    return a;
}

// A description as the game writes it: `notes` is what it leaves in the words and bits that say nothing.
static std::vector<uint8_t> Description(uint32_t notes, size_t parts, const std::string& vehicle, const std::string& name,
                                        uint32_t paint = 7) {
    std::vector<bool> bits;
    const auto put = [&](uint32_t v, int n) { while (n--) bits.push_back(v >> n & 1); };
    const auto text = [&](const std::string& s, size_t longest) {
        const size_t n = std::min(s.size() + 1, longest);
        put(uint32_t(n), 8);
        for (size_t i = 0; i < n; ++i) put(i < s.size() ? uint8_t(s[i]) : 0, 8);
    };
    put(notes, 32);
    while (bits.size() < market::kPaintNotesAt) put(uint32_t(bits.size() * 2654435761u) >> 31, 1);
    put(notes, 32);
    put(paint, 32);
    for (size_t i = 0; i < parts; ++i) put(uint32_t(i * 40503u) >> 3, 13);
    put(notes, 32);
    put(15, 32), put(1, 32), put(2, 32), put(0, 1);
    text(vehicle, market::kVehicleNameBytes), text(name, market::kCarNameBytes);
    while (bits.size() % 8) bits.push_back(notes & 1);
    std::vector<uint8_t> out(bits.size() / 8);
    for (size_t i = 0; i < bits.size(); ++i) out[i / 8] |= uint8_t(bits[i]) << (7 - i % 8);
    return out;
}

static void CarNames() {
    const auto hash = [](const std::vector<uint8_t>& d) { return market::CarHash(d.data(), d.size()); };
    bool same = true, other = true;
    for (size_t parts = 0; parts < 64; ++parts) {
        const std::string name(parts % 40, 'n'), vehicle = "vp_" + std::string(parts % 35, 'v');
        const auto a = hash(Description(0, parts, vehicle, name));
        for (const uint32_t notes : {0xFFFFFFFFu, 0x7013C0D0u, 0x18u, 1u, 0x01010101u})
            same &= a == hash(Description(notes, parts, vehicle, name));
        other &= a != hash(Description(0, parts, vehicle, name, 8)) && a != hash(Description(0, parts + 1, vehicle, name));
        if (parts % 40 < 33) other &= a != hash(Description(0, parts, vehicle, name + "x"));
    }
    Check(same, "what the game leaves in a description does not name a car");
    Check(other, "another car has another name");
    std::vector<uint8_t> noise;
    for (uint32_t i = 0; i < 1200; ++i) {
        market::CarHash(noise.data(), noise.size());
        noise.push_back(uint8_t(i * 2654435761u >> 24));
    }
    Check(market::CarHash(noise.data(), noise.size()) != market::CarHash(noise.data(), noise.size() - 1), "noise is read safely");
}

int main() {
    const auto a = Player(1), b = Player(2), c = Player(3), a2 = Player(4, 1);  // a2: a's second game
    const std::vector<vote::Player> room{a, b, c, a2};
    int64_t t = 1'000'000;

    {  // what goes on the wire
        const auto good = OfferBytes(Policy::kFriends, 5, {101, 102});
        Check(market::ValidRequest(good.data(), good.size()), "an offer is valid");
        Check(!market::ValidRequest(good.data(), good.size() - 1), "a cut offer is not");
        auto bad = good;
        bad[1] = 3;
        Check(!market::ValidRequest(bad.data(), bad.size()), "nor one with an unknown policy");
        const vote::StartAsk start;
        Check(!market::IsMarket(reinterpret_cast<const uint8_t*>(&start), sizeof(start)), "votes are told apart");
        CarNames();
        Check(market::VehicleHash("VP_x") == market::VehicleHash("vp_X"), "case does not matter");
    }
    {  // who sees what
        market::Book k;
        Check(k.Buy(2, Want(1, a.vip, 5), room, t).answer == Answer::kNotForSale, "nothing is for sale unasked");
        auto o = OfferBytes(Policy::kEveryone, 5);
        k.Offer(1, o.data(), t);
        Check(k.List(2, room, t).size() == 1 && k.List(3, room, t).size() == 1, "everyone sees it");
        Check(k.List(1, room, t).empty() && k.List(4, room, t).empty(), "not the seller, in either game");
        Check(k.Buy(4, Want(1, a.vip, 5), room, t).answer == Answer::kNotForSale, "who cannot buy it either");
        o = OfferBytes(Policy::kFriends, 5, {b.vip});
        k.Offer(1, o.data(), t);
        Check(k.List(2, room, t).size() == 1 && k.List(3, room, t).empty(), "friends only");
        Check(k.Buy(3, Want(1, a.vip, 5), room, t).answer == Answer::kNotForSale, "a stranger cannot buy");
        Check(k.Buy(2, Want(1, a.vip, 5), {b, c}, t).answer == Answer::kGone, "nor from another room");
        o = OfferBytes(Policy::kNobody, 5);
        k.Offer(1, o.data(), t);
        Check(k.List(2, room, t).empty(), "switched off at once");
        o = OfferBytes(Policy::kEveryone, 5);
        k.Offer(1, o.data(), t);
        Check(k.List(2, room, t + 60'000).empty(), "an offer nobody repeats ends");
    }
    {  // the seller changes cars between the look and the press
        market::Book k;
        auto o = OfferBytes(Policy::kEveryone, 5);
        k.Offer(1, o.data(), t);
        o = OfferBytes(Policy::kEveryone, 6);
        k.Offer(1, o.data(), t);
        Check(k.Buy(2, Want(1, a.vip, 5), room, t).answer == Answer::kChanged, "the old car is gone");
    }
    {  // one sale, whatever is repeated or lost
        market::Book k;
        auto o = OfferBytes(Policy::kEveryone, 5);
        k.Offer(1, o.data(), t);
        const auto first = k.Buy(2, Want(9, a.vip, 5), room, t);
        Check(first.answer == Answer::kApproved && first.fresh, "sold");
        const auto again = k.Buy(2, Want(9, a.vip, 5), room, t + 100);
        Check(again.sale == first.sale && !again.fresh, "a resend is the same sale");
        Check(k.Tick(t + 100).empty(), "no reward before the buyer has the car");
        Check(!k.Done(c.who, Finish(first.sale, true)), "nobody else can finish it");
        const market::Sale* sold = nullptr;
        Check(k.Done(b.who, Finish(first.sale, true), &sold) && sold, "the buyer finishes it");
        sold = nullptr;
        Check(k.Done(b.who, Finish(first.sale, true), &sold) && !sold, "once");
        Check(k.Done(b.who, Finish(first.sale, false)) && k.Tick(t + 200).size() == 1, "and cannot take it back");
        Check(k.Tick(t + 300).empty() && k.Tick(t + 5000).size() == 1, "the seller is told until it answers");
        k.Paid(b.who, first.sale);
        Check(k.Tick(t + 10'000).size() == 1, "only the seller takes the reward");
        auto back = a.who;
        back.sid = 77;
        k.Paid(back, first.sale);
        Check(k.Tick(t + 20'000).empty(), "also after coming back to the server");
        Check(k.Buy(2, Want(10, a.vip, 5), room, t + 5000).answer == Answer::kWait, "a moment between two cars");
        Check(k.Buy(2, Want(11, a.vip, 5), room, t + 11'000).answer == Answer::kAlready, "the same car once a day");
    }
    {  // a sale the buyer's game could not finish
        market::Book k;
        auto o = OfferBytes(Policy::kEveryone, 5);
        k.Offer(1, o.data(), t);
        const auto s = k.Buy(2, Want(1, a.vip, 5), room, t);
        Check(k.Done(b.who, Finish(s.sale, false)) && k.Tick(t).empty(), "no car, no reward");
        const auto lost = k.Buy(2, Want(2, a.vip, 5), room, t);
        Check(lost.answer == Answer::kApproved, "and it can be tried again");
        const auto next = k.Buy(2, Want(3, a.vip, 5), room, t);
        Check(next.answer == Answer::kApproved && next.sale != lost.sale, "one left hanging does not block");
        Check(k.Done(b.who, Finish(lost.sale, true)) && k.Tick(t).empty(), "nor pays later");
    }
    {  // two players feeding each other
        market::Book k;
        int sold = 0;
        for (int i = 0; i < 20; ++i) {
            const int64_t at = t + i * 20'000;
            const auto o = OfferBytes(Policy::kEveryone, uint64_t(100 + i));
            k.Offer(1, o.data(), at);
            const auto s = k.Buy(2, Want(uint32_t(i + 1), a.vip, uint64_t(100 + i)), room, at);
            if (s.answer == Answer::kApproved) ++sold, k.Done(b.who, Finish(s.sale, true));
        }
        Check(sold == int(market::kPerDay), "so many a day from one player");
        const auto o = OfferBytes(Policy::kEveryone, 500);
        k.Offer(1, o.data(), t + 500'000);
        Check(k.Buy(3, Want(1, a.vip, 500), room, t + 500'000).answer == Answer::kApproved, "others still can");
        (void)k.Tick(t + 25 * 3'600'000);
        Check(k.Idle(), "a day later all is forgotten");
    }
    if (!g_failures) std::puts("car_market_test: all passed");
    return g_failures ? 1 : 0;
}

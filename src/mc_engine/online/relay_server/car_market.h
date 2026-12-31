// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The relay's side of buying another player's car: what each player offers, to
// whom, which sale goes through, and the seller's reward until it is taken. No
// sockets and no clock: the relay passes the time and the players in. The wire
// is protocol/car_market_protocol.h.
//
// The seller keeps the car, as in Rate My Ride, and one sale moves the reward
// from the buyer's price to the seller. Memory only.
//

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "../protocol/car_market_protocol.h"
#include "vote_kick.h"  // vote::Who, vote::Player

namespace larecomp::market {

struct Times {
    int64_t offer = 3 * kOfferEveryMs + 5000;  // an offer nobody repeats
    int64_t between = 10'000;                  // one buyer, two cars
    int64_t undone = 10 * 60'000;              // a sale the buyer's game never finished
    int64_t day = 24 * 60 * 60'000;            // same car, kPerDay, and a reward nobody takes
    int64_t repeat = 2000;
};

constexpr size_t kPerDay = 5;  // cars one player buys from one other
constexpr size_t kSalesMax = 20'000;

struct Sale {
    enum class State : uint8_t { kApproved, kSold, kPaid };
    uint32_t id = 0, nonce = 0;
    State state = State::kApproved;
    vote::Who buyer, seller;
    std::string buyer_name, seller_name;
    uint64_t car = 0;
    int64_t at_ms = 0, next_push_ms = 0;
};

class Book {
public:
    explicit Book(Times times = {}) : times_(times) {}

    // `body` passed ValidRequest.
    void Offer(uint64_t sid, const uint8_t* body, int64_t now) {
        OfferAsk ask;
        std::memcpy(&ask, body, sizeof(ask));
        if (Policy(ask.policy) == Policy::kNobody || !ask.car) {
            offers_.erase(sid);
            return;
        }
        Offered& o = offers_[sid];
        o.policy = Policy(ask.policy);
        o.car = ask.car;
        o.vehicle = ask.vehicle;
        o.until_ms = now + times_.offer;
        o.friends.resize(ask.count);
        if (ask.count) std::memcpy(o.friends.data(), body + sizeof(ask), ask.count * sizeof(uint32_t));
    }

    // `room` = everyone in the viewer's room, the viewer included.
    std::vector<ListEntry> List(uint64_t viewer, const std::vector<vote::Player>& room, int64_t now) const {
        std::vector<ListEntry> out;
        const vote::Player* me = Find(room, viewer);
        if (!me) return out;
        for (const vote::Player& p : room) {
            const Offered* o = For(*me, p, now);
            if (o && out.size() < kListMax) out.push_back({p.vip, o->car, o->vehicle});
        }
        return out;
    }

    struct Result {
        Answer answer = Answer::kGone;
        uint32_t sale = 0;
        int64_t wait_ms = 0;
        bool fresh = false;  // not a resend
    };

    Result Buy(uint64_t buyer, const BuyAsk& ask, const std::vector<vote::Player>& room, int64_t now) {
        // The answer to this very question got lost.
        for (const Sale& s : sales_)
            if (s.buyer.sid == buyer && s.nonce == ask.nonce) return {Answer::kApproved, s.id};
        const vote::Player* me = Find(room, buyer);
        const auto seller = std::find_if(room.begin(), room.end(), [&](const auto& p) { return p.vip == ask.seller_vip; });
        if (!me || seller == room.end() || seller->who.sid == buyer) return {Answer::kGone};
        const Offered* o = For(*me, *seller, now);
        if (!o) return {Answer::kNotForSale};
        if (o->car != ask.car) return {Answer::kChanged};
        // The buyer's game asks for one car at a time: an older one it never finished did not happen.
        std::erase_if(sales_, [&](const Sale& s) {
            return s.state == Sale::State::kApproved && vote::SamePerson(s.buyer, me->who);
        });
        size_t today = 0;
        for (const Sale& s : sales_) {
            if (now - s.at_ms >= times_.day || !vote::SamePerson(s.buyer, me->who)) continue;
            if (now - s.at_ms < times_.between) return {Answer::kWait, 0, s.at_ms + times_.between - now};
            if (!vote::SamePerson(s.seller, seller->who)) continue;
            if (s.car == ask.car) return {Answer::kAlready};
            ++today;
        }
        if (today >= kPerDay) return {Answer::kEnough};
        if (sales_.size() >= kSalesMax) return {Answer::kWait, 0, times_.between};
        Sale s;
        s.id = ++next_id_;
        s.nonce = ask.nonce;
        s.buyer = me->who, s.seller = seller->who;
        s.buyer_name = me->name, s.seller_name = seller->name;
        s.car = ask.car;
        s.at_ms = now;
        sales_.push_back(std::move(s));
        return {Answer::kApproved, next_id_, 0, true};
    }

    // The buyer's game finished. False: not this player's sale. `sold` = the sale, the first time it is said.
    bool Done(const vote::Who& buyer, const DoneAsk& ask, const Sale** sold = nullptr) {
        const auto it = std::find_if(sales_.begin(), sales_.end(), [&](const Sale& s) { return s.id == ask.sale; });
        // A sale that is gone is acknowledged too, or the game would go on asking.
        if (it == sales_.end()) return true;
        if (!vote::SamePerson(it->buyer, buyer)) return false;
        if (it->state != Sale::State::kApproved) return true;
        if (!ask.bought) {
            sales_.erase(it);
            return true;
        }
        it->state = Sale::State::kSold;
        it->next_push_ms = 0;
        if (sold) *sold = &*it;
        return true;
    }

    void Paid(const vote::Who& seller, uint32_t sale) {
        for (Sale& s : sales_)
            if (s.id == sale && s.state == Sale::State::kSold && vote::SamePerson(s.seller, seller))
                s.state = Sale::State::kPaid;
    }

    // Forgets what is over. The sales whose seller is to be told now.
    std::vector<const Sale*> Tick(int64_t now) {
        std::erase_if(offers_, [&](const auto& o) { return now >= o.second.until_ms; });
        std::erase_if(sales_, [&](const Sale& s) {
            return now - s.at_ms >= (s.state == Sale::State::kApproved ? times_.undone : times_.day);
        });
        std::vector<const Sale*> out;
        for (Sale& s : sales_) {
            if (s.state != Sale::State::kSold || now < s.next_push_ms) continue;
            s.next_push_ms = now + times_.repeat;
            out.push_back(&s);
        }
        return out;
    }

    void Left(uint64_t sid) { offers_.erase(sid); }
    void Clear() { offers_.clear(); }
    bool Idle() const { return offers_.empty() && sales_.empty(); }
    // Numbers start here, so a restarted relay does not repeat the ones games remember.
    void Seed(uint32_t seed) { next_id_ = seed; }

private:
    struct Offered {
        Policy policy = Policy::kNobody;
        uint64_t car = 0;
        uint32_t vehicle = 0;
        int64_t until_ms = 0;
        std::vector<uint32_t> friends;
    };

    static const vote::Player* Find(const std::vector<vote::Player>& room, uint64_t sid) {
        const auto it = std::find_if(room.begin(), room.end(), [&](const auto& p) { return p.who.sid == sid; });
        return it == room.end() ? nullptr : &*it;
    }

    // What `seller` offers `buyer`; nobody buys from another game of their own.
    const Offered* For(const vote::Player& buyer, const vote::Player& seller, int64_t now) const {
        const auto it = offers_.find(seller.who.sid);
        if (it == offers_.end() || now >= it->second.until_ms || vote::SamePerson(buyer.who, seller.who)) return nullptr;
        const Offered& o = it->second;
        if (o.policy == Policy::kFriends &&
            std::find(o.friends.begin(), o.friends.end(), buyer.vip) == o.friends.end())
            return nullptr;
        return &o;
    }

    Times times_;
    uint32_t next_id_ = 0;
    std::unordered_map<uint64_t, Offered> offers_;
    std::vector<Sale> sales_;
};

}  // namespace larecomp::market

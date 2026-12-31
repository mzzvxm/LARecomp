// SPDX-License-Identifier: GPL-3.0-only
//
// A car description (what sub_8229B480 writes and sub_8229B4F0 reads) is a bit
// stream at +0 and its size in bytes at +8252. The game sends its own to every
// player of the room, so a buyer already has the car. It is kept as it came and
// read again into a CarConfig of ours:
//   sub_8238F550 / sub_8238ED78  mcCarConfig's constructor and destructor
//   sub_82618750 / sub_826185E0  the bit stream's constructor, and open for reading
//   sub_82390940                 mcCarConfig::Import(config, stream). car_guard.cpp mends
//                                what the game cannot produce inside it, and it puts another
//                                car in the place of one the game does not have.
// The purchase follows Rate My Ride's (sub_826AFFD8), check by check:
//   vehicle record +52           the packs it belongs to, against those installed (0x827E9174)
//   sub_826BF068                 unlocked in the career
//   LocalOptions +1340           cars owned
//   wallet +508                  money
//   sub_82397F10                 takes the performance parts off the copy
//   sub_8238B6E8                 adds it to the garage. With no room it gives money back, so
//                                the room is looked at first.
//   sub_826B94A8 / sub_826B93E0  take and give money
// The price is sub_826B0340's, the seller's reward sub_826B0BB8's.
//
#include "car_market.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/xam/title_channel.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "settings/larecomp_settings.h"
#include "discord_rpc/discord_rpc.h"  // RpcActivity
#include "mc_engine/core/player_save.h"
#include "mc_engine/hooks/owned_cars.h"
#include "mc_engine/online/friends/friends.h"
#include "mc_engine/online/online_common.h"
#include "mc_engine/online/online_speak_live.h"
#include "mc_engine/online/online_toast.h"
#include "mc_engine/online/protocol/car_market_protocol.h"
#include "mc_engine/online/protocol/identity_protocol.h"
#include "mc_engine/online/remote_players.h"
#include "mc_engine/online/system_link.h"
#include "mc_engine/online/vote_kick/vote_session.h"

REX_EXTERN(__imp__rex_sub_8229B480);

namespace larecomp::car_market {
namespace {

constexpr uint32_t kDescriptionSizeAt = 8252, kDescriptionMax = 8252;
constexpr uint32_t kCarSize = 8176, kCarParts = 20, kCarVehicle = 8109, kVehicleNameMax = 32;
constexpr uint32_t kStreamSize = 64;

constexpr uint32_t kLocalOptions = 0x8288E920, kOwnedCount = kLocalOptions + 1340;
constexpr uint32_t kWallet = 0x8287484C, kMoneyAt = 508;
constexpr uint32_t kCareer = 0x8286D8DC;
constexpr uint32_t kInstalledPacks = 0x827E9174;
constexpr uint32_t kVehicleTable = 0x828CD0A8, kVehicleSize = 104, kVehiclePrice = 44, kVehiclePacks = 52;

constexpr uint32_t kCarConstruct = 0x8238F550, kCarDestruct = 0x8238ED78, kCarImport = 0x82390940;
constexpr uint32_t kStreamConstruct = 0x82618750, kStreamOpen = 0x826185E0;
constexpr uint32_t kVehicleIndex = 0x82396408, kUnlocked = 0x826BF068;
constexpr uint32_t kPartsOff = 0x82397F10, kAddCar = 0x8238B6E8;
constexpr uint32_t kGiveMoney = 0x826B93E0, kTakeMoney = 0x826B94A8;

constexpr int32_t kReward = 10000;        // to the seller; the buyer pays it on top of the car
constexpr size_t kRewardsMax = 50;        // in one run, whatever a relay says
constexpr int64_t kShownMs = 500;         // a screen shows cars for sale
constexpr int64_t kListEveryMs = 2000, kListStaleMs = 7000;
constexpr int64_t kResendMs = 500, kDoneEveryMs = 1000, kDoneForMs = 10 * 60'000;
constexpr int kBuyTries = 8;
constexpr size_t kCarsKept = 96;          // more than a full room; a player sends a car again only when it changes

int64_t NowMs() { return vote_kick::Session::Now(); }

uint32_t Room() {
    return larecomp::online::VotesEnabled() ? vote_kick::session.Current() : 0;
}
bool Connected() { return larecomp::online::VotesEnabled() && SystemLinkOnlineConnected(); }

struct Car {
    uint64_t hash = 0;
    std::vector<uint8_t> bytes;
};

// Filled by the net update, the receive thread and the screens; emptied by the game's thread.
struct Shared {
    std::mutex mutex;
    std::deque<Car> cars;  // what the players drive, as they sent it, newest last
    uint64_t own_car = 0;
    uint32_t own_vehicle = 0;

    std::optional<std::vector<market::ListEntry>> list;
    std::deque<market::AnswerTell> answers;
    std::deque<uint32_t> done_acks;
    std::deque<market::SoldTell> sold;

    uint32_t items_room = 0;
    std::map<uint32_t, Item> items;
    std::optional<std::pair<uint32_t, uint64_t>> press;
    std::string said;
};
Shared& S() {
    static Shared* shared = new Shared();  // the other threads may outlive the statics
    return *shared;
}

std::atomic<int64_t> g_shown_at{INT64_MIN / 2};
std::atomic<bool> g_busy{false};

template <class T>
void Send(const T& ask) {
    if (Connected()) rex::xam::SendTitleMessage(vote::kFromGame, &ask, sizeof(ask));
}

PPCFunc* Find(uint32_t address) {
    auto* rt = REX_RUNTIME();
    return rt ? rt->FindFunction(address).value_or(nullptr) : nullptr;
}
template <class... Args>
uint32_t Call(uint32_t address, Args... args) {
    PPCFunc* fn = Find(address);
    return fn ? larecomp::guest::Call<uint32_t>(fn, uint32_t(args)...) : 0;
}

void Say(const std::string& text) {
    LARECOMP_APP_INFO("[car-market] {}", text);
    OnlineToastNotice(text.c_str());
    std::lock_guard<std::mutex> lock(S().mutex);
    S().said = text;
}

using Memory = rex::kernel::GuestAddressSpace;

// A CarConfig of ours with a received car in it, for the length of a scope. Game thread.
class LoadedCar {
 public:
    LoadedCar(Memory* mem, const Car& car, uint32_t vehicle) : mem_(mem) {
        static uint32_t block = 0;
        if (!block) block = mem->SystemHeapAlloc(kCarSize + kStreamSize + kDescriptionMax + 4, 0x20);
        if (!block || car.bytes.empty() || car.bytes.size() > kDescriptionMax || !Find(kCarConstruct) ||
            !Find(kCarImport) || !Find(kStreamOpen))
            return;
        const uint32_t stream = block + kCarSize, data = stream + kStreamSize;
        std::memset(mem->TranslateVirtual<uint8_t*>(block), 0, kCarSize + kStreamSize + kDescriptionMax + 4);
        std::memcpy(mem->TranslateVirtual<uint8_t*>(data), car.bytes.data(), car.bytes.size());
        car_ = block;
        Call(kCarConstruct, car_);
        Call(kStreamConstruct, stream);
        Call(kStreamOpen, stream, data, uint32_t(car.bytes.size()));
        Call(kCarImport, car_, stream);
        if (market::VehicleHash(GuestCStr(mem, car_ + kCarVehicle, kVehicleNameMax)) != vehicle) return;
        const int32_t index = int32_t(Call(kVehicleIndex, car_ + kCarVehicle));
        const uint32_t table = GuestRead32(mem, kVehicleTable);
        if (index >= 0 && IsGuestPtr(table)) record_ = table + uint32_t(index) * kVehicleSize;
    }
    ~LoadedCar() {
        if (car_) Call(kCarDestruct, car_);
    }
    LoadedCar(const LoadedCar&) = delete;
    LoadedCar& operator=(const LoadedCar&) = delete;

    uint32_t car() const { return car_; }
    uint32_t record() const { return record_; }  // 0: not a car this game has

 private:
    Memory* mem_;
    uint32_t car_ = 0, record_ = 0;
};

int32_t PriceOf(Memory* mem, uint32_t record) { return int32_t(GuestRead32(mem, record + kVehiclePrice)) + kReward; }

int32_t MoneyNow(Memory* mem) {
    const uint32_t wallet = GuestRead32(mem, kWallet);
    return IsGuestPtr(wallet) ? int32_t(GuestRead32(mem, wallet + kMoneyAt)) : 0;
}

Block BlockOf(Memory* mem, uint32_t record) {
    if (!record || PriceOf(mem, record) < kReward) return Block::kUnknown;
    if (!(GuestRead32(mem, record + kVehiclePacks) & GuestRead32(mem, kInstalledPacks))) return Block::kDownload;
    const uint32_t career = GuestRead32(mem, kCareer);
    if (!IsGuestPtr(career) || !(Call(kUnlocked, career, record) & 0xFF)) return Block::kLocked;
    const int32_t owned = int32_t(GuestRead32(mem, kOwnedCount));
    if (owned < 0 || uint32_t(owned) >= owned_cars::Cap()) return Block::kFull;
    if (MoneyNow(mem) < PriceOf(mem, record)) return Block::kMoney;
    return Block::kNone;
}

// Where the garage and the money may change: not while the garage shows, a race runs or a career loads.
const char* NotNow() {
    switch (RpcActivity()) {
        case LarecompDiscordState::Garage: return "Leave the garage to buy cars from players.";
        case LarecompDiscordState::Race: return "Finish the race to buy cars from players.";
        case LarecompDiscordState::Boot:
        case LarecompDiscordState::Loading:
        case LarecompDiscordState::MainMenu:
        case LarecompDiscordState::Credits: return "You cannot buy a car right now.";
        default: return PlayerSaveLoaded(larecomp::guest::Membase()) ? nullptr : "Load your career to buy cars.";
    }
}

market::Policy PolicyNow() {
    const std::string choice = larecomp::settings::online_car_sale.Get();
    return choice == "everyone"  ? market::Policy::kEveryone
           : choice == "friends" ? market::Policy::kFriends
                                 : market::Policy::kNobody;
}

// All of it on the game's thread.
class Market {
 public:
    void Tick(Memory* mem) {
        const int64_t now = NowMs();
        const uint32_t room = Room();
        if (room != room_) {
            room_ = room;
            list_.clear();
            known_.clear();
            list_next_ = offer_next_ = 0;
            offered_ = {};
            if (stage_ == Stage::kAsking) Stop("You left the room. Nothing was bought.");
            std::lock_guard<std::mutex> lock(S().mutex);
            S().items.clear();
            S().press.reset();
        }
        Seller(mem, now);
        Purchase(mem, now);
        if (!room || !Connected() || !SystemLinkSessionUp()) return;
        Offer(now);
        List(mem, now);
    }

 private:
    enum class Stage : uint8_t { kIdle, kAsking, kTelling };
    struct Known {
        uint32_t record = 0;
        bool read = false;
    };

    // ---- the seller ----

    void Offer(int64_t now) {
        std::vector<uint8_t> body(sizeof(market::OfferAsk));
        market::OfferAsk ask;
        ask.policy = uint8_t(PolicyNow());
        {
            std::lock_guard<std::mutex> lock(S().mutex);
            ask.car = S().own_car;
            ask.vehicle = S().own_vehicle;
        }
        if (!ask.car) ask.policy = uint8_t(market::Policy::kNobody);
        if (ask.policy == uint8_t(market::Policy::kFriends)) {
            if (now >= friends_next_) {
                friends_next_ = now + 2000;
                friends_ = FriendsHere();
            }
            ask.count = uint8_t(friends_.size());
        } else {
            friends_next_ = 0;
        }
        std::memcpy(body.data(), &ask, sizeof(ask));
        if (ask.count) {
            const auto* at = reinterpret_cast<const uint8_t*>(friends_.data());
            body.insert(body.end(), at, at + friends_.size() * sizeof(uint32_t));
        }
        if (body == offered_ && now < offer_next_) return;
        // Nothing for sale, and the relay knows: nothing to repeat.
        if (body == offered_ && ask.policy == uint8_t(market::Policy::kNobody) && ++quiet_ > 2) {
            offer_next_ = INT64_MAX;
            return;
        }
        if (body != offered_) quiet_ = 0;
        offered_ = body;
        offer_next_ = now + market::kOfferEveryMs;
        rex::xam::SendTitleMessage(vote::kFromGame, body.data(), body.size());
    }

    static std::vector<uint32_t> FriendsHere() {
        std::set<std::string> nicks;
        for (const auto& person : friends::GetView().friends) nicks.insert(identity::NormalizeNick(person.nick));
        std::vector<uint32_t> out;
        for (const auto& player : online::RemoteList()) {
            const std::string nick = identity::NormalizeNick(player.tag);
            if (player.vip && !nick.empty() && nicks.count(nick) && out.size() < market::kFriendsMax)
                out.push_back(player.vip);
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    void Seller(Memory* mem, int64_t) {
        std::deque<market::SoldTell> sold;
        {
            std::lock_guard<std::mutex> lock(S().mutex);
            sold.swap(S().sold);
        }
        if (sold.empty() || !Connected()) return;
        // The relay says it again until answered: a reward waits for the career to be there.
        auto* base = larecomp::guest::Membase();
        const uint32_t wallet = GuestRead32(mem, kWallet);
        if (!PlayerSaveLoaded(base) || !IsGuestPtr(wallet)) return;
        for (const market::SoldTell& s : sold) {
            if (!paid_.count(s.sale)) {
                paid_.insert(s.sale);
                if (paid_.size() <= kRewardsMax) {
                    Call(kGiveMoney, wallet, uint32_t(kReward));
                    PlayerSaveQuietly(base);
                    Say(vote::CleanName(s.buyer) + " bought your car. You earned " + Money(kReward) + ".");
                }
            }
            market::PaidAsk paid;
            paid.sale = s.sale;
            Send(paid);
        }
    }

    // ---- the buyer ----

    void List(Memory* mem, int64_t now) {
        const bool shown = now - g_shown_at.load(std::memory_order_relaxed) < kShownMs;
        if (shown && now >= list_next_) {
            list_next_ = now + kListEveryMs;
            Send(market::ListAsk{});
        }
        std::optional<std::vector<market::ListEntry>> fresh;
        {
            std::lock_guard<std::mutex> lock(S().mutex);
            fresh.swap(S().list);
        }
        if (fresh) list_ = std::move(*fresh), list_at_ = now;
        if (!list_.empty() && now - list_at_ > kListStaleMs) list_.clear();
        if (!shown || now < items_next_) return;
        items_next_ = now + 250;

        std::map<uint32_t, Item> items;
        bool read = false;
        for (const market::ListEntry& e : list_) {
            Item item;
            item.car = e.car;
            Known& known = known_[e.car];
            if (!known.read && !read) {
                if (const auto car = CarOf(e.car)) {
                    read = true;  // one a time, not to hold the frame
                    known.read = true;
                    known.record = LoadedCar(mem, *car, e.vehicle).record();
                }
            }
            if (known.read) {
                item.block = BlockOf(mem, known.record);
                item.price = item.block == Block::kUnknown ? 0 : PriceOf(mem, known.record);
            }
            items[e.vip] = item;
        }
        if (known_.size() > 256) known_.clear();
        std::lock_guard<std::mutex> lock(S().mutex);
        S().items_room = room_;
        S().items.swap(items);
    }

    static std::optional<Car> CarOf(uint64_t hash) {
        std::lock_guard<std::mutex> lock(S().mutex);
        for (const Car& car : S().cars)
            if (car.hash == hash) return car;
        return {};
    }

    void Purchase(Memory* mem, int64_t now) {
        std::optional<std::pair<uint32_t, uint64_t>> press;
        std::deque<market::AnswerTell> answers;
        std::deque<uint32_t> acks;
        {
            std::lock_guard<std::mutex> lock(S().mutex);
            press.swap(S().press);
            answers.swap(S().answers);
            acks.swap(S().done_acks);
        }
        if (stage_ == Stage::kTelling) {
            if (std::find(acks.begin(), acks.end(), done_.sale) != acks.end() || now >= tell_until_) {
                stage_ = Stage::kIdle;
            } else if (now >= next_) {
                next_ = now + kDoneEveryMs;
                Send(done_);
            }
        }
        if (stage_ == Stage::kAsking) {
            for (const market::AnswerTell& a : answers) {
                if (a.nonce != ask_.nonce) continue;
                if (market::Answer(a.answer) == market::Answer::kApproved)
                    Take(mem, a.sale, now);
                else
                    Stop(Words(a));
                break;
            }
        }
        if (stage_ == Stage::kAsking && now >= next_) {
            next_ = now + kResendMs;
            if (tries_-- > 0)
                Send(ask_);
            else
                Stop("No answer from the server. Nothing was bought.");
        }
        if (press && stage_ == Stage::kIdle) Begin(mem, press->first, press->second);
        g_busy.store(stage_ != Stage::kIdle, std::memory_order_relaxed);
    }

    void Begin(Memory* mem, uint32_t vip, uint64_t hash) {
        if (const char* why = NotNow()) return Say(why);
        const auto entry = std::find_if(list_.begin(), list_.end(), [&](const auto& e) { return e.vip == vip; });
        if (entry == list_.end()) return Say("That car is not for sale anymore.");
        const auto car = CarOf(hash);
        if (!car || entry->car != hash) return Say("That player changed cars. Look at the new one first.");
        car_ = *car;  // the very car the player pressed on, whatever the seller sends from here on
        vehicle_ = entry->vehicle;
        {
            const LoadedCar loaded(mem, car_, vehicle_);
            if (const Block block = BlockOf(mem, loaded.record()); block != Block::kNone) return Say(Why(block));
            price_ = PriceOf(mem, loaded.record());
        }
        ask_.nonce = ask_.nonce ? ask_.nonce + 1 : uint32_t(std::time(nullptr)) | 1u;
        ask_.seller_vip = vip;
        ask_.car = hash;
        tries_ = kBuyTries;
        next_ = 0;
        stage_ = Stage::kAsking;
        std::lock_guard<std::mutex> lock(S().mutex);
        S().said = "Buying...";
    }

    // The relay let the sale through: the car and the money change in one step, or neither does.
    void Take(Memory* mem, uint32_t sale, int64_t now) {
        const std::string failed = Pay(mem);
        done_.sale = sale;
        done_.bought = failed.empty();
        tell_until_ = now + kDoneForMs;
        next_ = 0;
        stage_ = Stage::kTelling;
        Say(failed.empty() ? "Car bought for " + Money(price_) + ". It is in your garage." : failed);
        car_ = {};
    }

    std::string Pay(Memory* mem) {
        if (const char* why = NotNow()) return why;
        auto* base = larecomp::guest::Membase();
        const LoadedCar loaded(mem, car_, vehicle_);
        if (const Block block = BlockOf(mem, loaded.record()); block != Block::kNone) return Why(block);
        if (PriceOf(mem, loaded.record()) != price_) return "The price changed. Nothing was bought.";
        if (!Find(kPartsOff) || !Find(kAddCar) || !Find(kTakeMoney)) return "Nothing was bought.";
        Call(kPartsOff, loaded.car() + kCarParts);
        if (int32_t(Call(kAddCar, kLocalOptions, loaded.car())) < 0) return "The car did not fit in your garage.";
        Call(kTakeMoney, GuestRead32(mem, kWallet), uint32_t(price_));
        PlayerSaveQuietly(base);
        return {};
    }

    void Stop(const std::string& words) {
        stage_ = Stage::kIdle;
        car_ = {};
        Say(words);
    }

    static std::string Words(const market::AnswerTell& a) {
        switch (market::Answer(a.answer)) {
            case market::Answer::kApproved: break;
            case market::Answer::kGone: return "That player is not in your room anymore.";
            case market::Answer::kNotForSale: return "That car is not for sale anymore.";
            case market::Answer::kChanged: return "That player changed cars. Look at the new one first.";
            case market::Answer::kWait:
                return "You just bought a car. Wait " + std::to_string(std::max<int>(1, a.wait_sec)) + " s.";
            case market::Answer::kAlready: return "You bought this car from this player already.";
            case market::Answer::kEnough: return "You bought enough cars from this player today.";
        }
        return "The server refused the sale.";
    }

    uint32_t room_ = 0;
    std::vector<uint8_t> offered_;
    std::vector<uint32_t> friends_;
    int64_t offer_next_ = 0, friends_next_ = 0;
    int quiet_ = 0;
    std::set<uint32_t> paid_;

    std::vector<market::ListEntry> list_;
    std::map<uint64_t, Known> known_;
    int64_t list_at_ = 0, list_next_ = 0, items_next_ = 0;

    Stage stage_ = Stage::kIdle;
    market::BuyAsk ask_;
    market::DoneAsk done_;
    Car car_;
    uint32_t vehicle_ = 0;
    int32_t price_ = 0;
    int tries_ = 0;
    int64_t next_ = 0, tell_until_ = 0;
};

bool ReadDescription(Memory* mem, uint32_t description, const uint8_t*& bytes, uint32_t& size) {
    if (!mem || !IsGuestPtr(description)) return false;
    size = GuestRead32(mem, description + kDescriptionSizeAt);
    if (size < 16 || size > kDescriptionMax) return false;
    bytes = mem->TranslateVirtual<const uint8_t*>(description);
    return true;
}

}  // namespace

void Shown() { g_shown_at.store(NowMs(), std::memory_order_relaxed); }

std::optional<Item> ForSale(uint32_t vip) {
    std::lock_guard<std::mutex> lock(S().mutex);
    const auto it = S().items.find(vip);
    if (!vip || S().items_room != Room() || it == S().items.end()) return {};
    return it->second;
}

void Buy(uint32_t vip, uint64_t car) {
    if (Busy()) return;
    std::lock_guard<std::mutex> lock(S().mutex);
    S().press = {vip, car};
}

bool Busy() { return g_busy.load(std::memory_order_relaxed); }

std::string Said() {
    std::lock_guard<std::mutex> lock(S().mutex);
    return S().said;
}
void ClearSaid() {
    std::lock_guard<std::mutex> lock(S().mutex);
    S().said.clear();
}

std::string Money(int32_t amount) {
    std::string digits = std::to_string(std::max(amount, 0));
    for (int at = int(digits.size()) - 3; at > 0; at -= 3) digits.insert(size_t(at), ",");
    return "$" + digits;
}

const char* Why(Block block) {
    switch (block) {
        case Block::kNone: return "";
        case Block::kReading: return "Reading the car...";
        case Block::kUnknown: return "Your game does not have this car.";
        case Block::kDownload: return "This car needs downloadable content.";
        case Block::kLocked: return "You have not unlocked this car yet.";
        case Block::kFull: return "Your garage is full.";
        case Block::kMoney: return "You do not have enough money.";
    }
    return "";
}

void OnTitleMessage(const uint8_t* body, size_t len) {
    if (!len || !Connected()) return;
    Shared& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    switch (market::Tell(body[0])) {
        case market::Tell::kList: {
            market::ListHead head;
            if (len < sizeof(head)) return;
            std::memcpy(&head, body, sizeof(head));
            if (head.count > market::kListMax || len != sizeof(head) + head.count * sizeof(market::ListEntry)) return;
            std::vector<market::ListEntry> list(head.count);
            if (head.count) std::memcpy(list.data(), body + sizeof(head), len - sizeof(head));
            s.list = std::move(list);
            return;
        }
        case market::Tell::kAnswer: {
            market::AnswerTell answer;
            if (vote::Read(body, len, answer) && s.answers.size() < 8) s.answers.push_back(answer);
            return;
        }
        case market::Tell::kDoneAck: {
            market::DoneAckTell ack;
            if (vote::Read(body, len, ack) && s.done_acks.size() < 8) s.done_acks.push_back(ack.sale);
            return;
        }
        case market::Tell::kSold: {
            market::SoldTell sold;
            if (vote::Read(body, len, sold) && s.sold.size() < 16) s.sold.push_back(sold);
            return;
        }
    }
}

void CarReceived(uint32_t description) {
    auto* mem = larecomp::guest::AddressSpace();
    const uint8_t* bytes = nullptr;
    uint32_t size = 0;
    if (!Connected() || !ReadDescription(mem, description, bytes, size)) return;
    Car car;
    car.hash = market::CarHash(bytes, size);
    car.bytes.assign(bytes, bytes + size);
    std::lock_guard<std::mutex> lock(S().mutex);
    std::erase_if(S().cars, [&](const Car& c) { return c.hash == car.hash; });
    S().cars.push_back(std::move(car));
    if (S().cars.size() > kCarsKept) S().cars.pop_front();
}

void CarSent(uint32_t description, uint32_t car) {
    auto* mem = larecomp::guest::AddressSpace();
    const uint8_t* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadDescription(mem, description, bytes, size) || !IsGuestPtr(car)) return;
    const uint64_t hash = market::CarHash(bytes, size);
    const uint32_t vehicle = market::VehicleHash(GuestCStr(mem, car + kCarVehicle, kVehicleNameMax));
    std::lock_guard<std::mutex> lock(S().mutex);
    S().own_car = hash;
    S().own_vehicle = vehicle;
}

void GuestTick() {
    static Market* market = new Market();
    if (auto* mem = larecomp::guest::AddressSpace()) market->Tick(mem);
}

}  // namespace larecomp::car_market

// Writes the player's own car for another player: r3 = the description, r4 = the CarConfig.
extern "C" REX_FUNC(rex_sub_8229B480) {
    const uint32_t description = ctx.r3.u32, car = ctx.r4.u32;
    __imp__rex_sub_8229B480(ctx, base);
    larecomp::car_market::CarSent(description, car);
}

#else  // REXGLUE_HAS_XEO3_TARGET

namespace larecomp::car_market {
void Shown() {}
std::optional<Item> ForSale(uint32_t) { return {}; }
void Buy(uint32_t, uint64_t) {}
bool Busy() { return false; }
std::string Said() { return {}; }
void ClearSaid() {}
std::string Money(int32_t) { return {}; }
const char* Why(Block) { return ""; }
void OnTitleMessage(const uint8_t*, size_t) {}
void CarReceived(uint32_t) {}
void CarSent(uint32_t, uint32_t) {}
void GuestTick() {}
}  // namespace larecomp::car_market

#endif  // REXGLUE_HAS_XEO3_TARGET

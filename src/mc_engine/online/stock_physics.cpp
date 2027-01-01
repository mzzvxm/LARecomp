#ifndef REXGLUE_HAS_XEO3_TARGET
//
// Stock physics online.
//
// A car's physics are one file, resources/vehicle/<car>/<car>.xct, and its class comes from another place, a list of
// performance samples by car name. So a file of a fast car under the name of a slow one races in the slow one's class.
//
// The file is compared with the one the game ships for that car (modloader/stock_cars.h; a car only a mod brings goes by
// its donor's) when it is loaded, and the differing values are kept from both. The game's values are the ones in the loaded
// file while a session is up, or while online is on and the player is in one of the two events that post times to a
// leaderboard without a session of others: Goal Attack and the tournament. The mod's are everywhere else, the career with
// online on included. The model, the wheels and the rest of the mod are not touched.
//
// In an event the side is picked once, by whether online is on when it begins, and kept to its end: online can be switched
// at any time (F4). An event begun offline keeps the mods' physics, and its time stays off the leaderboard of the server
// when online is on by the finish. A restart from the race menu is still the same event.
//
// The performance samples are the game's all the time online is on: a room and the tournament look at the car's class before
// the session or the event is there.
//
// A server can allow physics of its own (server_tunes.h): in a room of it, a car one of its mods brings runs on the file that
// server has, and on its class rating. Not on the file here, which may have been edited: the server's values take the place of
// the game's in the same exchange, so a car is always on one of the two. The events that post times stay on the game's, also
// on such a server, because without a leaderboard of its own its players' times go to another one's.
//
// Every machine does this to every car it loads, the other players' and the opponents' too. A car is simulated by the
// machine that drives it, so a build with this taken out is not held back by it.
//
//   sub_822AAA18  mcCar's loader: r3 = loader; the car's name is at +8109 of the CarConfig at +60, else +52. The name inside
//                 the file is the name of the car it was made for, which is not this one's when it was swapped.
//   sub_82361650  the end of it: r3 = vehicle type (the loaded file), r4 = its name, r5 = its model. Fills in the sizes the
//                 file leaves at zero.
//   sub_823618E8  type to live car, between base and mods: r3 = type, r4 = car, f1 = share of the upgrades.
//   sub_82361988  the same, part by part: r3 = type, r4 = car, r5 = CarConfig.
//   sub_82336128  mcCar::Update: r3 = car. With the byte at +116 set it goes through the two above again.
//   sub_8255D7F0  the sizes of one vehSim, for sub_82361650: from the model where the file has zero, and the inertia from the size
//                 times the float at 0x82008F38.
//   sub_8239C698  the performance samples of a car name in r3: name hash, then three of {int mod, float performance,
//                 float speed}; null for an unrated car.
//
// The object at +8 of the one at +700 of *0x8286F1D8 has a byte for each of the two events: +796 Goal Attack, +797 the
// tournament. They are up from the menu's start until the player leaves the event, not until the finish: Return to Cruise
// (sub_82665ED0), the garage (sub_82666408), abort (sub_82666230) and the other ways out of the race menu clear them, a
// restart does not. sub_822D0438 goes by them when it decides at the finish where a time is posted (sub_822CF208,
// sub_822CF3D8; nothing else gets to the post, sub_8229D2E0). At +800 is the race the last best time is known of, and at
// +804 that time; a slower one is not posted.
#include "stock_physics.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include <rex/ppc/context.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/modloader/modloader.h"
#include "mc_engine/modloader/stock_cars.h"
#include "online_common.h"
#include "online_enabled.h"
#include "online_toast.h"
#include "settings/immortal.h"
#include "server_tunes.h"
#include "stock_physics_rules.h"
#include "system_link.h"

REX_EXTERN(__imp__rex_sub_822AAA18);
REX_EXTERN(__imp__rex_sub_82361650);
REX_EXTERN(__imp__rex_sub_823618E8);
REX_EXTERN(__imp__rex_sub_82361988);
REX_EXTERN(__imp__rex_sub_82336128);
REX_EXTERN(__imp__rex_sub_8239C698);
REX_EXTERN(__imp__rex_sub_8229D2E0);

namespace larecomp::stock_physics {
namespace {

using GuestMemory = rex::kernel::GuestAddressSpace;

constexpr uint32_t kLoaderNextConfig = 60;
constexpr uint32_t kLoaderConfig = 52;
constexpr uint32_t kConfigVehicle = 8109;  // char[32]
constexpr uint32_t kCarConfig = 132;
constexpr uint32_t kCarApplyAgain = 116;   // byte
constexpr uint32_t kSamplesAt = 4;
constexpr uint32_t kVehicleNameMax = 32;
constexpr uint32_t kCarManager = 0x82874374;  // +8 the local racer, +48 of it the car
constexpr uint32_t kEventsRoot = 0x8286F1D8;
constexpr uint32_t kGoalAttack = 796;      // byte
constexpr uint32_t kTournament = 797;      // byte
constexpr uint32_t kStatsWorker = 24;      // the object sub_8229D2E0 gets
constexpr uint32_t kBestTimeRace = 800;
constexpr uint32_t kInertiaOfSize = 0x82008F38;  // float

struct GuestImage {
    GuestMemory* memory;
    uint8_t* at(uint32_t pointer, uint32_t size) const {
        return IsGuestPtr(pointer) && IsGuestPtr(pointer + size) ? memory->TranslateVirtual<uint8_t*>(pointer) : nullptr;
    }
};

// What is known of a car by name, for the whole run: the mods do not change while the game is up.
struct Known {
    std::string name;
    std::string stock_car;  // whose values the stock side is
    Plan plan;              // to the game's values
    bool modded = false;    // a mod changed them
    bool logged = false;    // since the rule came into force

    // For the server's side, of a car a mod's file is for: what the mod's file came to.
    std::vector<uint8_t> own;
    Filled raw, filled, natural;
    float inertia = 0.0f;
    std::string server_mod;  // empty: the server has nothing for this car
    Plan server;             // to the server's values
    bool edited = false;     // the file here is not the server's
};

struct Rated {
    std::string car;
    Samples mod, stock, server;  // `server` is not complete when the server has none for it
    Samples held;                // what the object holds
};

// Whose values a loaded car has.
enum class Side { kMods, kGame, kServer };

struct State {
    std::mutex mutex;
    std::map<std::string, Known> cars;                 // under mutex, as the rest
    std::unordered_map<uint32_t, Known*> types;        // loaded files that have something to change
    struct Live {
        uint32_t epoch;  // its values were taken in
        const Known* car;
    };
    std::unordered_map<uint32_t, Live> live;           // cars on the road with one of those files
    std::unordered_map<uint32_t, Rated> samples;       // sample object -> both sides, equal ones included
    std::shared_ptr<const server_tunes::Tunes> tunes = std::make_shared<const server_tunes::Tunes>();
};
State& g_state = larecomp::Leak<State>();

// Whose physics the event being driven has, from its beginning to its end.
enum class EventSide { kNone, kGame, kMods };
std::atomic<EventSide> g_event{EventSide::kNone};

std::atomic<bool> g_in_force{false};
std::atomic<bool> g_online{false};
std::atomic<bool> g_room{false};  // in a room, and in no event that posts times
std::atomic<uint32_t> g_epoch{1};
std::atomic<bool> g_any_live{false};
std::atomic<bool> g_ticked{false};

// The car being loaded on this thread, for sub_82361650 inside sub_822AAA18.
struct Loading {
    std::string name;
    Samples rating;
};
thread_local const Loading* t_loading = nullptr;

bool OnlineNow() { return OnlineEnabled() || SystemLinkSessionUp(); }

bool InForceNow() { return SystemLinkSessionUp() || g_event.load() == EventSide::kGame; }

// Until the first frame the switches themselves are asked, so a car loaded before it is right too.
bool Online() { return g_ticked.load() ? g_online.load() : OnlineNow(); }
bool InForce() { return g_ticked.load() ? g_in_force.load() : InForceNow(); }

bool Room() { return g_ticked.load() && g_room.load(); }

Side SideOf(const Known& car) {
    if (!InForce()) return Side::kMods;
    return Room() && !car.server_mod.empty() ? Side::kServer : Side::kGame;
}

// Whether the car the player drives has physics a mod changed.
bool PlayerCarModded(GuestMemory* memory) {
    uint32_t object = GuestRead32(memory, kCarManager);
    for (const uint32_t next : {8u, 48u}) {
        if (!IsGuestPtr(object)) return false;
        object = GuestRead32(memory, object + next);
    }
    std::lock_guard<std::mutex> lock(g_state.mutex);
    const auto found = g_state.live.find(object);
    return found != g_state.live.end() && found->second.car->modded;
}

Samples ReadGuestSamples(GuestMemory* memory, uint32_t object) {
    Samples samples;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t from = object + kSamplesAt + 12 * i;
        samples.at[i] = {static_cast<int32_t>(GuestRead32(memory, from)), AsFloat(GuestRead32(memory, from + 4)),
                         AsFloat(GuestRead32(memory, from + 8))};
    }
    return samples;
}

void WriteGuestSamples(GuestMemory* memory, uint32_t object, const Samples& samples) {
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t to = object + kSamplesAt + 12 * i;
        GuestWrite32(memory, to, static_cast<uint32_t>(samples.at[i].mod));
        GuestWrite32(memory, to + 4, std::bit_cast<uint32_t>(samples.at[i].performance));
        GuestWrite32(memory, to + 8, std::bit_cast<uint32_t>(samples.at[i].speed));
    }
}

// Puts the side in force into a loaded file. Under the mutex.
void Enforce(GuestMemory* memory, uint32_t type) {
    const auto found = g_state.types.find(type);
    if (found == g_state.types.end()) return;
    Known& car = *found->second;
    const Side side = SideOf(car);
    const bool stock = side != Side::kMods;
    const uint32_t lost = Write(GuestImage{memory}, type, side == Side::kServer ? car.server : car.plan, stock);
    if (lost) LARECOMP_APP_WARN("[stock-physics] {}: {} value(s) out of reach", car.name, lost);
    if (stock && !car.logged) {
        car.logged = true;
        if (side == Side::kServer)
            LARECOMP_APP_INFO("[stock-physics] {}: on the physics of the server's mod {}{}", car.name, car.server_mod,
                              car.edited ? ", not on the file here, which is another" : "");
        else if (car.modded)
            LARECOMP_APP_INFO("[stock-physics] {}: on the physics of {}", car.name, car.stock_car);
    }
}

// Takes what the server allows for a car, or that it allows nothing. Under the mutex.
void TakeServerSide(Known& car) {
    car.server_mod.clear();
    car.edited = false;
    const auto found = g_state.tunes->find(car.name);
    if (found == g_state.tunes->end() || car.own.empty()) return;
    std::vector<uint8_t> data = found->second.data;
    const FileImage own{car.own}, server{data};
    Plan plan = Compare(own, own.root(), server, server.root());
    if (plan.missing) {
        LARECOMP_APP_WARN("[stock-physics] {}: the server's file does not fit this one; it is not used", car.name);
        return;
    }
    const Filled raw = ReadFilled(server, server.root());
    AddFilled(plan, car.filled, raw == car.raw ? car.filled : FillIn(raw, car.natural, car.inertia));
    car.edited = static_cast<bool>(plan);
    Unite(car.plan, plan);  // the file may hold any of the three when a side is written into it
    car.server = std::move(plan);
    car.server_mod = found->second.mod;
}

void TakeServerRating(Rated& rated) {
    const auto found = g_state.tunes->find(rated.car);
    rated.server = found == g_state.tunes->end() ? Samples{} : found->second.rating;
}

// Whether a car's class is the server's: only along with its physics. A car that is not loaded yet goes by what the server
// has for it. Under the mutex.
bool RatedByServer(const Rated& rated) {
    if (!Room() || !rated.server.complete()) return false;
    const auto found = g_state.cars.find(rated.car);
    return found == g_state.cars.end() || !found->second.server_mod.empty();
}

// First load of a car: finds the game's file for it and what is different. `type` holds the mod's values, and the sizes it
// left at zero are filled in here. Not under the mutex: it reads archives and calls the game.
Known Learn(GuestMemory* memory, const Loading& loading, uint32_t type, uint32_t file_name, uint32_t model) {
    const std::string& name = loading.name;
    const GuestImage image{memory};
    const auto finish = [&] {
        larecomp::guest::Call<uint32_t>(__imp__rex_sub_82361650, type, file_name, model);
    };
    Known car;
    car.name = name;
    const Filled raw = ReadFilled(image, type);
    finish();

    // The game's own file stays as it is, also when it is the one of the cars that have no physics of their own. Not when a
    // mod brings it: the mod may be the server's, and the server's file another.
    const bool from_mod = !mc::modloader::ModRawFile("resources/vehicle/" + name + "/" + name + ".xct").empty();
    std::vector<uint8_t> shipped;
    if (!from_mod && mc::modloader::ReadShippedTune(name, shipped)) {
        const FileImage own{shipped};
        const Plan plan = Compare(image, type, own, own.root());
        if (!plan && !plan.missing && raw == ReadFilled(own, own.root())) return car;
    }

    if (from_mod) {
        if (!Sound(image, type)) LARECOMP_APP_WARN("[stock-physics] {}: its parts lie over each other or are missing", name);
        car.own = CopyPhysics(image, type);
        car.raw = raw;
        car.filled = ReadFilled(image, type);
        WriteFilled(image, type, Filled{});
        finish();
        car.natural = ReadFilled(image, type);
        WriteFilled(image, type, car.filled);
        car.inertia = AsFloat(GuestRead32(memory, kInertiaOfSize));
    }

    const bool motorcycle = ReadFloat(image, type, kMassAt) < kBikeMassBelow;
    mc::modloader::StockTune stock;
    if (!mc::modloader::FindStockTune(name, loading.rating, motorcycle, stock)) {
        LARECOMP_APP_WARN("[stock-physics] {}: no physics of the game's to compare with", name);
        return car;
    }
    car.stock_car = stock.car;

    const FileImage file{stock.data};
    car.plan = Compare(image, type, file, file.root());
    const Filled stock_raw = ReadFilled(file, file.root());
    if (raw != stock_raw) {
        const Filled mod_filled = ReadFilled(image, type);
        WriteFilled(image, type, stock_raw);
        finish();
        AddFilled(car.plan, mod_filled, ReadFilled(image, type));
        WriteFilled(image, type, mod_filled);
    }
    car.modded = static_cast<bool>(car.plan);
    if (car.modded)
        LARECOMP_APP_INFO("[stock-physics] {}: {} value(s) differ from {}'s ({:.0f} hp, top gear {:.0f} mph; the game's "
                          "{:.0f} hp, {:.0f} mph)", name, car.plan.changes.size(), stock.car,
                          ReadFloat(image, type, kPowerAt), ReadFloat(image, type, kTopGearAt),
                          ReadFloat(file, file.root(), kPowerAt), ReadFloat(file, file.root(), kTopGearAt));
    if (car.plan.missing)
        LARECOMP_APP_WARN("[stock-physics] {}: {} value(s) the game's file has are not in this one", name,
                          car.plan.missing);
    return car;
}

// Same levels with the same numbers, in any order. The game reads the numbers its own way, so not to the last bit.
bool SameSamples(const Samples& a, const Samples& b) {
    for (const Sample& sample : a.at) {
        const Sample* other = b.find(sample.mod);
        if (!other || std::fabs(other->performance - sample.performance) > 1e-4f ||
            std::fabs(other->speed - sample.speed) > 1e-4f)
            return false;
    }
    return true;
}

}  // namespace

void Tick() {
    g_online.store(OnlineNow());
    if (!InTimedEvent())
        g_event.store(EventSide::kNone);
    else if (g_event.load() == EventSide::kNone)
        g_event.store(OnlineEnabled() ? EventSide::kGame : EventSide::kMods);
    const bool stock = InForceNow();
    const bool room = SystemLinkSessionUp() && g_event.load() != EventSide::kGame;
    const bool changed = (g_in_force.exchange(stock) != stock) | (g_room.exchange(room) != room);
    g_ticked.store(true);
    server_tunes::Tick();
    const auto tunes = server_tunes::Current();
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (tunes != g_state.tunes) {
        g_state.tunes = tunes;
        for (auto& [name, car] : g_state.cars) TakeServerSide(car);
        for (auto& [object, rated] : g_state.samples) TakeServerRating(rated);
    } else if (!changed) {
        return;
    }
    ++g_epoch;
    for (auto& [name, car] : g_state.cars) car.logged = false;
    if (!g_state.types.empty())
        LARECOMP_APP_INFO("[stock-physics] {} loaded car(s) go to {} physics", g_state.types.size(),
                          !stock ? "the mods'" : room ? "the game's or the server's" : "the game's");
}

bool InTimedEvent() {
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory) return false;
    uint32_t object = GuestRead32(memory, kEventsRoot);
    for (const uint32_t next : {700u, 8u}) {
        if (!IsGuestPtr(object)) return false;
        object = GuestRead32(memory, object + next);
    }
    if (!IsGuestPtr(object)) return false;
    const uint8_t* bytes = memory->TranslateVirtual<uint8_t*>(object);
    return bytes[kGoalAttack] || bytes[kTournament];
}

Standing StandingOf(const std::string& vehicle) {
    if (!server_tunes::Settled()) return Standing::kNone;
    std::lock_guard<std::mutex> lock(g_state.mutex);
    const auto found = g_state.cars.find(vehicle);
    if (found == g_state.cars.end()) return Standing::kNone;
    const Known& car = found->second;
    if (!car.server_mod.empty()) return car.edited ? Standing::kEdited : car.modded ? Standing::kAllowed : Standing::kNone;
    return car.modded ? Standing::kStock : Standing::kNone;
}

}  // namespace larecomp::stock_physics

using namespace larecomp::stock_physics;

extern "C" REX_FUNC(rex_sub_822AAA18) {
    const uint32_t loader = ctx.r3.u32;
    auto* memory = larecomp::guest::AddressSpace();
    Loading loading;
    if (memory && IsGuestPtr(loader)) {
        uint32_t config = GuestRead32(memory, loader + kLoaderNextConfig);
        if (!config) config = GuestRead32(memory, loader + kLoaderConfig);
        if (IsGuestPtr(config)) loading.name = LowerName(GuestCStr(memory, config + kConfigVehicle, kVehicleNameMax));
        bool known = loading.name.empty();
        if (!known) {
            std::lock_guard<std::mutex> lock(g_state.mutex);
            known = g_state.cars.contains(loading.name);
        }
        if (!known) {
            const uint32_t samples =
                larecomp::guest::Call<uint32_t>(__imp__rex_sub_8239C698, config + kConfigVehicle);
            if (IsGuestPtr(samples)) loading.rating = ReadGuestSamples(memory, samples);
        }
    }
    const Loading* outer = t_loading;
    t_loading = &loading;
    __imp__rex_sub_822AAA18(ctx, base);
    t_loading = outer;
}

extern "C" REX_FUNC(rex_sub_82361650) {
    const uint32_t type = ctx.r3.u32, file_name = ctx.r4.u32, model = ctx.r5.u32;
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !IsGuestPtr(type) || !t_loading || t_loading->name.empty()) {
        __imp__rex_sub_82361650(ctx, base);
        return;
    }
    const auto known = [&]() -> Known* {
        const auto found = g_state.cars.find(t_loading->name);
        return found == g_state.cars.end() ? nullptr : &found->second;
    };
    std::unique_lock<std::mutex> lock(g_state.mutex);
    Known* car = known();
    lock.unlock();
    if (car) {
        __imp__rex_sub_82361650(ctx, base);
        lock.lock();
    } else {
        Known learned = Learn(memory, *t_loading, type, file_name, model);
        lock.lock();
        const auto [place, added] = g_state.cars.try_emplace(t_loading->name, std::move(learned));
        car = &place->second;
        if (added) TakeServerSide(*car);
    }
    if (car->modded || !car->own.empty()) {
        g_state.types[type] = car;
        Enforce(memory, type);
    } else {
        g_state.types.erase(type);  // the address may have been another car's
    }
}

extern "C" REX_FUNC(rex_sub_823618E8) {
    const uint32_t type = ctx.r3.u32, car = ctx.r4.u32;
    if (auto* memory = larecomp::guest::AddressSpace()) {
        std::lock_guard<std::mutex> lock(g_state.mutex);
        if (const auto found = g_state.types.find(type); found != g_state.types.end()) {
            Enforce(memory, type);
            g_state.live[car] = {g_epoch.load(), found->second};
        } else if (!g_state.live.empty()) {
            g_state.live.erase(car);
        }
        g_any_live.store(!g_state.live.empty());
    }
    __imp__rex_sub_823618E8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82361988) {
    const uint32_t type = ctx.r3.u32;
    if (auto* memory = larecomp::guest::AddressSpace()) {
        std::lock_guard<std::mutex> lock(g_state.mutex);
        Enforce(memory, type);
    }
    __imp__rex_sub_82361988(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82336128) {
    const uint32_t car = ctx.r3.u32;
    if (g_any_live.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(g_state.mutex);
        const auto found = g_state.live.find(car);
        if (found != g_state.live.end() && found->second.epoch != g_epoch.load()) {
            auto* memory = larecomp::guest::AddressSpace();
            if (memory && IsGuestPtr(GuestRead32(memory, car + kCarConfig)))
                GuestWrite8(memory, car + kCarApplyAgain, 1);
        }
    }
    __imp__rex_sub_82336128(ctx, base);
}

// Posts a time: r3 = the stats worker in the object with the event bytes.
extern "C" REX_FUNC(rex_sub_8229D2E0) {
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || g_event.load() != EventSide::kMods || !PlayerCarModded(memory)) {
        __imp__rex_sub_8229D2E0(ctx, base);
        return;
    }
    // The best time known is this one now. The next finish asks the leaderboard again, so that a run on the game's physics
    // is not measured against it.
    GuestWrite32(memory, ctx.r3.u32 - kStatsWorker + kBestTimeRace, 0xFFFFFFFFu);
    if (!larecomp::OnlineEnabled()) {
        __imp__rex_sub_8229D2E0(ctx, base);
        return;
    }
    LARECOMP_APP_INFO("[stock-physics] time not posted: the event began offline, on the mods' physics");
    larecomp::OnlineToastNotice("Time not posted: this event began offline on modded physics.");
    ctx.r3.u64 = 0;
}

extern "C" REX_FUNC(rex_sub_8239C698) {
    const uint32_t name = ctx.r3.u32;
    __imp__rex_sub_8239C698(ctx, base);
    const uint32_t object = ctx.r3.u32;
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !IsGuestPtr(object) || !IsGuestPtr(name)) return;
    std::lock_guard<std::mutex> lock(g_state.mutex);
    auto found = g_state.samples.find(object);
    if (found == g_state.samples.end()) {
        Rated rated;
        rated.mod = rated.stock = rated.held = ReadGuestSamples(memory, object);
        const std::string car = rated.car = LowerName(GuestCStr(memory, name, kVehicleNameMax));
        Samples stock;
        if (mc::modloader::FindStockSamples(car, stock) && stock.complete() && !SameSamples(rated.mod, stock)) {
            rated.stock = stock;
            LARECOMP_APP_INFO("[stock-physics] {}: a mod changed its class rating; online it has the game's", car);
        }
        TakeServerRating(rated);
        found = g_state.samples.emplace(object, rated).first;
    }
    Rated& rated = found->second;
    const Samples& wanted = !Online() ? rated.mod : RatedByServer(rated) ? rated.server : rated.stock;
    if (rated.held == wanted) return;
    rated.held = wanted;
    WriteGuestSamples(memory, object, wanted);
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include "stock_physics.h"
namespace larecomp::stock_physics {
void Tick() {}
Standing StandingOf(const std::string&) { return Standing::kNone; }
bool InTimedEvent() { return false; }
}  // namespace larecomp::stock_physics
#endif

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
//   sub_8239C698  the performance samples of a car name in r3: name hash, then three of {int mod, float performance,
//                 float speed}; null for an unrated car.
//
// While the game's values are in force the physics of the car being driven are also watched (physics_watch.h): a value
// written into memory by another program is put back, without a word to anybody. The live car is looked at before each of
// its updates, its file four times a second and before the game reads it. sub_823816D8, r4 = car, is the one place besides
// the two above that works out live values, every frame of the abilities that need it.
//
// The nitro of that car is looked after the same way (mcCarNitro at +664 of the object at +8 of the car: +4 its tuning, which
// starts with how many a car gets, s16; +14 what a refill goes up to, s16; +18 how many are left, s16; +28 how much of the
// running one is left, float; +32 one is running, byte; +33 unlimited, byte, the AI's). It is looked at before each update,
// before a use and before the running one goes on. More of it comes from these alone:
//   sub_823457D8  reset, r3 = nitro
//   sub_82345820  use, r3 = nitro: one less left, and it is running
//   sub_822A6DE0, sub_822ADA78  refill
//   sub_8232B540, sub_8237CC30, sub_8237CC68  pickup
// sub_82345988, r3 = nitro, is the button, and sub_82345A80, r3 = nitro, the running one going on.
//
// The game's own unlimited nitro cheat is the byte at 0x8288E5B0. sub_82387B38 clears it when a room or the tournament is
// entered, and nothing looks after it from there on, so it is held at zero while the game's values are in force. The other
// cheats, and the damage, the ability and the speed of the car, are in car_state_watch.cpp.
//
// The object at +8 of the one at +700 of *0x8286F1D8 has a byte for each of the two events: +796 Goal Attack, +797 the
// tournament. They are up from the menu's start until the player leaves the event, not until the finish: Return to Cruise
// (sub_82665ED0), the garage (sub_82666408), abort (sub_82666230) and the other ways out of the race menu clear them, a
// restart does not. sub_822D0438 goes by them when it decides at the finish where a time is posted (sub_822CF208,
// sub_822CF3D8; nothing else gets to the post, sub_8229D2E0). At +800 is the race the last best time is known of, and at
// +804 that time; a slower one is not posted.
#include "stock_physics.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

#include <rex/ppc/context.h>

#include "car_state_watch.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/modloader/stock_cars.h"
#include "online_common.h"
#include "online_enabled.h"
#include "online_toast.h"
#include "physics_watch.h"
#include "settings/immortal.h"
#include "stock_physics_rules.h"
#include "system_link.h"

REX_EXTERN(__imp__rex_sub_822AAA18);
REX_EXTERN(__imp__rex_sub_82361650);
REX_EXTERN(__imp__rex_sub_823618E8);
REX_EXTERN(__imp__rex_sub_82361988);
REX_EXTERN(__imp__rex_sub_82336128);
REX_EXTERN(__imp__rex_sub_823816D8);
REX_EXTERN(__imp__rex_sub_8239C698);
REX_EXTERN(__imp__rex_sub_8229D2E0);
REX_EXTERN(__imp__rex_sub_823457D8);
REX_EXTERN(__imp__rex_sub_82345820);
REX_EXTERN(__imp__rex_sub_82345988);
REX_EXTERN(__imp__rex_sub_82345A80);
REX_EXTERN(__imp__rex_sub_822A6DE0);
REX_EXTERN(__imp__rex_sub_822ADA78);
REX_EXTERN(__imp__rex_sub_8232B540);
REX_EXTERN(__imp__sub_8237CC30);
REX_EXTERN(__imp__sub_8237CC68);

namespace larecomp::stock_physics {
namespace {

using GuestMemory = rex::kernel::GuestAddressSpace;

constexpr uint32_t kLoaderNextConfig = 60;
constexpr uint32_t kLoaderConfig = 52;
constexpr uint32_t kConfigVehicle = 8109;  // char[32]
constexpr uint32_t kCarConfig = 132;
constexpr uint32_t kCarType = 76;
constexpr uint32_t kCarApplyAgain = 116;   // byte
constexpr uint32_t kSamplesAt = 4;
constexpr uint32_t kVehicleNameMax = 32;
constexpr uint32_t kCarManager = 0x82874374;  // +8 the local racer, +48 of it the car
constexpr uint32_t kEventsRoot = 0x8286F1D8;
constexpr uint32_t kGoalAttack = 796;      // byte
constexpr uint32_t kTournament = 797;      // byte
constexpr uint32_t kStatsWorker = 24;      // the object sub_8229D2E0 gets
constexpr uint32_t kBestTimeRace = 800;
constexpr uint32_t kCarVehicle = 8;
constexpr uint32_t kVehicleNitro = 664;
constexpr uint32_t kNitroTune = 4;         // -> s16, how many a car gets
constexpr uint32_t kNitroRefill = 14;      // s16
constexpr uint32_t kNitroCount = 18;       // s16
constexpr uint32_t kNitroBoost = 28;       // float
constexpr uint32_t kNitroRunning = 32;     // byte
constexpr uint32_t kNitroUnlimited = 33;   // byte
constexpr uint32_t kUnlimitedNitroCheat = 0x8288E5B0;  // byte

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
    Plan plan;
    bool logged = false;    // since the rule came into force
};

struct KeptFile {
    Snapshot values;
    uint32_t load = 0;      // which load of a file this is; an address gets used again
};

struct Rated {
    Samples mod, stock;
    bool stock_in = false;  // which side the object holds
};

struct State {
    std::mutex mutex;
    std::map<std::string, Known> cars;                 // under mutex, as the rest
    std::unordered_map<uint32_t, Known*> types;        // loaded files that have something to change
    std::unordered_map<uint32_t, uint32_t> live;       // car -> the epoch its values were taken in
    std::unordered_map<uint32_t, Rated> samples;       // sample object -> both sides, equal ones included
    std::unordered_map<uint32_t, KeptFile> files;  // loaded file -> its values with the game's side in
};
State& g_state = larecomp::Leak<State>();

// Whose physics the event being driven has, from its beginning to its end.
enum class EventSide { kNone, kGame, kMods };
std::atomic<EventSide> g_event{EventSide::kNone};

std::atomic<bool> g_in_force{false};
std::atomic<bool> g_online{false};
std::atomic<uint32_t> g_epoch{1};
std::atomic<bool> g_any_live{false};
std::atomic<bool> g_ticked{false};

// Off only in a build made to find out what the game itself writes: differences are logged and left alone.
#ifdef LARECOMP_PHYSICS_WATCH_LOG_ONLY
constexpr bool kPutBack = false;
#else
constexpr bool kPutBack = true;
#endif
constexpr uint32_t kFileCheckEvery = 15;  // updates of the car
constexpr uint32_t kMostLogged = 40;
// More than this at once is another car's set of values, or a whole table of cheats. Either way the game works them out
// again from the file, which is right for whatever car it is.
constexpr uint32_t kMostWrittenBack = 16;

// Which car a copy of live values is of. The game builds the next car at the address of the last one.
struct LiveCar {
    uint32_t car = 0, type = 0, load = 0, config = 0;
    uint32_t objects[3] = {};
    bool operator==(const LiveCar&) const = default;
};

// The car being driven. All but `car` under the mutex of g_state.
struct Watch {
    std::atomic<uint32_t> car{0};
    LiveCar of;  // whose values `live` holds
    Snapshot live;
    std::atomic<uint32_t> nitro_object{0};  // the one `nitro` is of; read without the mutex to pass by the other cars'
    NitroWatch nitro;
    LiveCar nitro_of;
    uint32_t updates = 0;
    uint32_t logged = 0;
    std::set<std::string> seen;
};
Watch& g_watch = larecomp::Leak<Watch>();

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

uint8_t GuestRead8(GuestMemory* memory, uint32_t address) {
    return *memory->TranslateVirtual<const uint8_t*>(address);
}

uint32_t PlayerCar(GuestMemory* memory) {
    uint32_t object = GuestRead32(memory, kCarManager);
    for (const uint32_t next : {8u, 48u}) {
        if (!IsGuestPtr(object)) return 0;
        object = GuestRead32(memory, object + next);
    }
    return IsGuestPtr(object) ? object : 0;
}

// Whether the car the player drives has physics a mod changed.
bool PlayerCarModded(GuestMemory* memory) {
    const uint32_t object = PlayerCar(memory);
    std::lock_guard<std::mutex> lock(g_state.mutex);
    return g_state.live.contains(object);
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
    const bool stock = InForce();
    const uint32_t lost = Write(GuestImage{memory}, type, car.plan, stock);
    if (lost) LARECOMP_APP_WARN("[stock-physics] {}: {} value(s) out of reach", car.name, lost);
    if (stock && !car.logged) {
        car.logged = true;
        LARECOMP_APP_INFO("[stock-physics] {}: on the physics of {}", car.name, car.stock_car);
    }
}

// Each value is logged once per run; one that is held by another program would fill the log.
void LogChanged(const char* where, const char* name, const Place& place, uint32_t found, uint32_t kept) {
    const std::string key = std::string(where) + name + std::to_string(place.first) + "/" + std::to_string(place.second) +
                            "/" + std::to_string(place.at);
    if (g_watch.logged >= kMostLogged || !g_watch.seen.insert(key).second) return;
    ++g_watch.logged;
    if (place.size == 4)
        LARECOMP_APP_INFO("[physics-watch] {}: {} (+{}/+{}/+{}) was changed in memory, {:08X} ({:g}) for {:08X} ({:g}){}",
                          where, name, place.first, place.second, place.at, found, AsFloat(found), kept, AsFloat(kept),
                          kPutBack ? "; put back" : "");
    else
        LARECOMP_APP_INFO("[physics-watch] {}: {} (+{}/+{}/+{}) was changed in memory, {:X} for {:X}{}", where, name,
                          place.first, place.second, place.at, found, kept, kPutBack ? "; put back" : "");
}

bool Watched(uint32_t car) { return car && car == g_watch.car.load(std::memory_order_relaxed) && InForce(); }

// Under the mutex, as the two after it.
void CheckFile(GuestMemory* memory, uint32_t type) {
    const auto found = g_state.files.find(type);
    if (found == g_state.files.end()) return;
    found->second.values.RestoreFile(GuestImage{memory}, type, kPutBack,
                              [](const char* name, const Place& place, uint32_t is, uint32_t kept) {
                                  LogChanged("file", name, place, is, kept);
                              });
}

// The levels and factors in the car's config the live values are worked out with. The game never writes others than these
// (car_guard.cpp has where that comes from, and does the same to a car that comes from a save or from another player).
void CheckConfig(GuestMemory* memory, uint32_t config) {
    constexpr uint32_t kLevels = 28, kLevelCount = 13, kOverride = 60, kGrip = 61;
    const auto check = [&](uint32_t at, uint8_t kept, const char* name) {
        const uint8_t found = GuestRead8(memory, config + at);
        if (found == kept) return;
        LogChanged("config", name, Place{0, 0, static_cast<uint16_t>(at), 1}, found, kept);
        if (kPutBack) GuestWrite8(memory, config + at, kept);
    };
    for (uint32_t i = 0; i < kLevelCount; ++i)
        check(kLevels + i, std::min<uint8_t>(GuestRead8(memory, config + kLevels + i), 2), "upgrade level");
    check(kOverride, 0xFF, "performance override");
    for (uint32_t i = 0; i < 3; ++i) check(kGrip + i, 100, "grip factor");
}

Nitro ReadNitro(GuestMemory* memory, uint32_t object) {
    return {static_cast<int16_t>(GuestRead16(memory, object + kNitroCount)),
            static_cast<int16_t>(GuestRead16(memory, object + kNitroRefill)),
            AsFloat(GuestRead32(memory, object + kNitroBoost)), GuestRead8(memory, object + kNitroRunning) != 0};
}

void ForgetNitro() {
    g_watch.nitro.Clear();
    g_watch.nitro_object.store(0);
}

// The count of the car's own tuning, which is one of the watched live values.
bool NitrosAtStart(GuestMemory* memory, uint32_t object, int32_t& start) {
    const uint32_t tune = GuestRead32(memory, object + kNitroTune);
    if (!IsGuestPtr(tune)) return false;
    start = static_cast<int16_t>(GuestRead16(memory, tune));
    return true;
}

// Takes back nitro the game did not give.
void SettleNitro(GuestMemory* memory) {
    const uint32_t object = g_watch.nitro.object();
    int32_t start = 0;
    if (!object || !NitrosAtStart(memory, object, start)) return;
    if (kPutBack) {
        if (GuestRead8(memory, kUnlimitedNitroCheat)) GuestWrite8(memory, kUnlimitedNitroCheat, 0);
        if (GuestRead8(memory, object + kNitroUnlimited)) GuestWrite8(memory, object + kNitroUnlimited, 0);
    }
    const Nitro now = ReadNitro(memory, object);
    const Nitro kept = g_watch.nitro.Settle(now, start);
    const auto put_back = [&](bool same, const char* name, uint32_t at, uint8_t size, uint32_t found, uint32_t value) {
        if (same) return;
        LogChanged("nitro", name, Place{0, 0, static_cast<uint16_t>(at), size}, found, value);
        if (!kPutBack) return;
        if (size == 4) GuestWrite32(memory, object + at, value);
        else if (size == 2) GuestWrite16(memory, object + at, static_cast<uint16_t>(value));
        else GuestWrite8(memory, object + at, static_cast<uint8_t>(value));
    };
    put_back(now.count == kept.count, "left", kNitroCount, 2, static_cast<uint16_t>(now.count),
             static_cast<uint16_t>(kept.count));
    put_back(now.refill == kept.refill, "refill", kNitroRefill, 2, static_cast<uint16_t>(now.refill),
             static_cast<uint16_t>(kept.refill));
    put_back(now.boost == kept.boost, "boost", kNitroBoost, 4, std::bit_cast<uint32_t>(now.boost),
             std::bit_cast<uint32_t>(kept.boost));
    put_back(now.running == kept.running, "running", kNitroRunning, 1, now.running, kept.running);
}

LiveCar WhichCar(GuestMemory* memory, uint32_t car) {
    LiveCar which{car, GuestRead32(memory, car + kCarType), 0, GuestRead32(memory, car + kCarConfig)};
    const auto file = g_state.files.find(which.type);
    if (file != g_state.files.end()) which.load = file->second.load;
    which.objects[0] = GuestRead32(memory, car + kLiveInput);
    which.objects[1] = GuestRead32(memory, car + kLiveSim);
    which.objects[2] = GuestRead32(memory, car + kLiveGyro);
    return which;
}

// Before an update of the car. Begins only on live values that are known to be right: the tuning is one of them.
void CheckNitro(GuestMemory* memory, uint32_t car) {
    const uint32_t vehicle = GuestRead32(memory, car + kCarVehicle);
    const uint32_t object = IsGuestPtr(vehicle) ? GuestRead32(memory, vehicle + kVehicleNitro) : 0;
    if (!IsGuestPtr(object)) return ForgetNitro();
    const LiveCar which = WhichCar(memory, car);
    if (g_watch.nitro.object() != object || !(g_watch.nitro_of == which)) {
        ForgetNitro();
        int32_t start = 0;
        if (!g_watch.live || !(g_watch.of == which) || !NitrosAtStart(memory, object, start)) return;
        const Nitro now = ReadNitro(memory, object);
        g_watch.nitro.Begin(object, now, start);
        g_watch.nitro_of = which;
        g_watch.nitro_object.store(object);
    }
    SettleNitro(memory);
}

// Around a place of the game that changes nitro: `object` is whose, or 0 where that is not at hand. With `gives`, what the
// car has after it is right.
template <class Original>
void AroundNitro(uint32_t object, bool gives, Original&& original) {
    const uint32_t watched = g_watch.nitro_object.load(std::memory_order_relaxed);
    auto* memory = watched && (!object || object == watched) ? larecomp::guest::AddressSpace() : nullptr;
    if (!memory) return original();
    {
        std::lock_guard<std::mutex> lock(g_state.mutex);
        SettleNitro(memory);
    }
    original();
    if (!gives) return;
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_watch.nitro.object() == watched) g_watch.nitro.Given(ReadNitro(memory, watched));
}

// Before an update of a car. Without a copy of its values (it was just chosen, or the rule just came into force) the game
// is asked to work them out again, and the copy is taken from that: what is there now may have been changed before.
void CheckLive(GuestMemory* memory, uint32_t car) {
    const uint32_t config = GuestRead32(memory, car + kCarConfig), type = GuestRead32(memory, car + kCarType);
    if (IsGuestPtr(config)) CheckConfig(memory, config);
    if (!g_watch.live) Enforce(memory, type);  // the file may still have the mod's side in, which is nobody's doing
    if (g_watch.updates++ % kFileCheckEvery == 0) CheckFile(memory, type);
    const GuestImage image{memory};
    if (g_watch.live && g_watch.of == WhichCar(memory, car)) {
        const auto count = [](const char*, const Place&, uint32_t, uint32_t) {};
        const uint32_t changed = g_watch.live.RestoreLive(image, car, false, count);
        if (!changed) return;
        g_watch.live.RestoreLive(image, car, kPutBack && changed <= kMostWrittenBack,
                                 [](const char* name, const Place& place, uint32_t is, uint32_t kept) {
                                     LogChanged("car", name, place, is, kept);
                                 });
        if (changed <= kMostWrittenBack) return;
    }
    g_watch.live.Clear();
    if (IsGuestPtr(config) && g_state.files.contains(type)) GuestWrite8(memory, car + kCarApplyAgain, 1);
}

// The game has just worked out the live values of a car.
void TakeLive(GuestMemory* memory, uint32_t car) {
    const bool watched = Watched(car);
    if (!watched && !g_in_force.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (watched) {
        g_watch.live.TakeLive(GuestImage{memory}, car);
        g_watch.of = WhichCar(memory, car);
    } else if (g_watch.of.car == car) {
        g_watch.live.Clear();  // a new car at the address of the one that was driven, before it is the driven one
    }
}

// First load of a car: finds the game's file for it and what is different. `type` holds the mod's values, and the sizes it
// left at zero are filled in here. Not under the mutex: it reads archives and calls the game.
Known Learn(GuestMemory* memory, const Loading& loading, uint32_t type, uint32_t file_name, uint32_t model) {
    const std::string& name = loading.name;
    const GuestImage image{memory};
    const auto finish = [&] {
        larecomp::guest::Call<uint32_t>(__imp__rex_sub_82361650, type, file_name, model);
    };
    Known car{name, {}, {}, false};
    const Filled raw = ReadFilled(image, type);
    finish();

    // The game's own file stays as it is, also when it is the one of the cars that have no physics of their own.
    std::vector<uint8_t> shipped;
    if (mc::modloader::ReadShippedTune(name, shipped)) {
        const FileImage own{shipped};
        const Plan plan = Compare(image, type, own, own.root());
        if (!plan && !plan.missing && raw == ReadFilled(own, own.root())) return car;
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
    if (car.plan)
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
    const bool changed = g_in_force.exchange(stock) != stock;
    g_ticked.store(true);
    auto* memory = larecomp::guest::AddressSpace();
    const uint32_t driven = stock && memory ? PlayerCar(memory) : 0;
    if (g_watch.car.exchange(driven) != driven) {
        std::lock_guard<std::mutex> lock(g_state.mutex);
        g_watch.live.Clear();
        ForgetNitro();
        larecomp::car_state::Forget();
    }
    if (!changed) return;
    std::lock_guard<std::mutex> lock(g_state.mutex);
    g_watch.live.Clear();
    ForgetNitro();
    ++g_epoch;
    for (auto& [name, car] : g_state.cars) car.logged = false;
    if (!g_state.types.empty())
        LARECOMP_APP_INFO("[stock-physics] {} loaded car(s) go to {} physics", g_state.types.size(),
                          stock ? "the game's" : "the mods'");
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

bool Modded(const std::string& vehicle) {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    const auto found = g_state.cars.find(vehicle);
    return found != g_state.cars.end() && found->second.plan;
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
        car = &g_state.cars.try_emplace(t_loading->name, std::move(learned)).first->second;
    }
    Write(GuestImage{memory}, type, car->plan, true);
    static uint32_t loads = 0;
    KeptFile& kept = g_state.files[type];
    kept.values.TakeFile(GuestImage{memory}, type);
    kept.load = ++loads;
    if (car->plan) {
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
        if (g_state.types.contains(type)) {
            Enforce(memory, type);
            g_state.live[car] = g_epoch.load();
        } else if (!g_state.live.empty()) {
            g_state.live.erase(car);
        }
        g_any_live.store(!g_state.live.empty());
        if (Watched(car)) CheckFile(memory, type);
    }
    __imp__rex_sub_823618E8(ctx, base);
    if (auto* memory = larecomp::guest::AddressSpace()) TakeLive(memory, car);
}

extern "C" REX_FUNC(rex_sub_82361988) {
    const uint32_t type = ctx.r3.u32, car = ctx.r4.u32;
    if (auto* memory = larecomp::guest::AddressSpace()) {
        std::lock_guard<std::mutex> lock(g_state.mutex);
        Enforce(memory, type);
        if (Watched(car)) CheckFile(memory, type);
    }
    __imp__rex_sub_82361988(ctx, base);
    if (auto* memory = larecomp::guest::AddressSpace()) TakeLive(memory, car);
}

extern "C" REX_FUNC(rex_sub_823816D8) {
    const uint32_t car = ctx.r4.u32;
    __imp__rex_sub_823816D8(ctx, base);
    if (auto* memory = larecomp::guest::AddressSpace()) TakeLive(memory, car);
}

extern "C" REX_FUNC(rex_sub_82336128) {
    const uint32_t car = ctx.r3.u32;
    if (g_any_live.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(g_state.mutex);
        const auto found = g_state.live.find(car);
        if (found != g_state.live.end() && found->second != g_epoch.load()) {
            auto* memory = larecomp::guest::AddressSpace();
            if (memory && IsGuestPtr(GuestRead32(memory, car + kCarConfig)))
                GuestWrite8(memory, car + kCarApplyAgain, 1);
        }
    }
    if (Watched(car)) {
        if (auto* memory = larecomp::guest::AddressSpace()) {
            std::lock_guard<std::mutex> lock(g_state.mutex);
            CheckLive(memory, car);
            CheckNitro(memory, car);
            larecomp::car_state::Check(memory, car);
        }
    }
    __imp__rex_sub_82336128(ctx, base);
}

extern "C" REX_FUNC(rex_sub_823457D8) {
    AroundNitro(ctx.r3.u32, true, [&] { __imp__rex_sub_823457D8(ctx, base); });
}

extern "C" REX_FUNC(rex_sub_82345820) {
    const uint32_t object = ctx.r3.u32;
    AroundNitro(object, true, [&] {
        // The game does not get here without any left, unless the count was changed since it looked.
        if (object == g_watch.nitro_object.load(std::memory_order_relaxed) && kPutBack) {
            auto* memory = larecomp::guest::AddressSpace();
            if (static_cast<int16_t>(GuestRead16(memory, object + kNitroCount)) <= 0) return;
        }
        __imp__rex_sub_82345820(ctx, base);
    });
}

extern "C" REX_FUNC(rex_sub_82345988) {
    AroundNitro(ctx.r3.u32, false, [&] { __imp__rex_sub_82345988(ctx, base); });
}

extern "C" REX_FUNC(rex_sub_82345A80) {
    AroundNitro(ctx.r3.u32, false, [&] { __imp__rex_sub_82345A80(ctx, base); });
}

extern "C" REX_FUNC(rex_sub_822A6DE0) {
    AroundNitro(0, true, [&] { __imp__rex_sub_822A6DE0(ctx, base); });
}

extern "C" REX_FUNC(rex_sub_822ADA78) {
    AroundNitro(0, true, [&] { __imp__rex_sub_822ADA78(ctx, base); });
}

extern "C" REX_FUNC(rex_sub_8232B540) {
    AroundNitro(0, true, [&] { __imp__rex_sub_8232B540(ctx, base); });
}

extern "C" REX_FUNC(sub_8237CC30) {
    AroundNitro(0, true, [&] { __imp__sub_8237CC30(ctx, base); });
}

extern "C" REX_FUNC(sub_8237CC68) {
    AroundNitro(0, true, [&] { __imp__sub_8237CC68(ctx, base); });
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
        rated.mod = rated.stock = ReadGuestSamples(memory, object);
        const std::string car = LowerName(GuestCStr(memory, name, kVehicleNameMax));
        Samples stock;
        if (mc::modloader::FindStockSamples(car, stock) && stock.complete() && !SameSamples(rated.mod, stock)) {
            rated.stock = stock;
            LARECOMP_APP_INFO("[stock-physics] {}: a mod changed its class rating; online it has the game's", car);
        }
        found = g_state.samples.emplace(object, rated).first;
    }
    Rated& rated = found->second;
    const bool online = Online();
    if (rated.stock_in == online || rated.mod == rated.stock) return;
    rated.stock_in = online;
    WriteGuestSamples(memory, object, online ? rated.stock : rated.mod);
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include "stock_physics.h"
namespace larecomp::stock_physics {
void Tick() {}
bool Modded(const std::string&) { return false; }
bool InTimedEvent() { return false; }
}  // namespace larecomp::stock_physics
#endif

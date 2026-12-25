#include "tire_choice.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <set>

#include "hooks_internal.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/modloader/mod_rules.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#endif

namespace larecomp::tire_choice {
namespace {

// The vehicle catalog (sub_8239ACA0 builds it from the wheel lists). Its tire
// names are an array of string pointers with a u16 count; a block of the same
// name in a later list adds to the same tire.
constexpr uint32_t kCatalogPtr = 0x828CD0F8u;
constexpr uint32_t kCatalogTireNames = 64;
constexpr uint32_t kCatalogTireCount = 68;
// The tires the game ships come first: tir_car and tir_bike.
constexpr uint32_t kShippedTires = 2;
constexpr uint32_t kMaxTires = 64;
constexpr size_t kMaxName = 100;  // the list reader's own buffer

std::mutex g_mutex;
std::map<std::string, std::string> g_labels;  // under g_mutex, by lowercase name

std::string Lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool GuestPointer(uint32_t address) { return address >= 0x10000u && address < 0xF0000000u; }

std::string DefaultLabel(std::string_view name) {
    constexpr std::string_view kPrefix = "tir_car_";
    if (name.starts_with(kPrefix)) name.remove_prefix(kPrefix.size());
    std::string out(name);
    for (char& c : out)
        c = c == '_' ? ' ' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

uint16_t Key(std::string_view name) {
    uint32_t hash = 2166136261u;  // FNV-1a, folded to 16 bits
    for (const char c : Lower(name)) hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
    const uint16_t key = static_cast<uint16_t>(hash ^ (hash >> 16));
    return key == kRegular ? uint16_t{1} : key;
}

void SetLabel(std::string_view name, std::string_view label) {
    std::lock_guard lock(g_mutex);
    g_labels[Lower(name)] = std::string(label);
}

std::vector<Tire> Installed(const uint8_t* base) {
    std::vector<Tire> tires;
    if (!base) return tires;
    const uint32_t catalog = ReadGuestU32(base, kCatalogPtr);
    if (!GuestPointer(catalog)) return tires;
    const uint32_t names = ReadGuestU32(base, catalog + kCatalogTireNames);
    const uint32_t count = (uint32_t(base[catalog + kCatalogTireCount]) << 8) |
                           base[catalog + kCatalogTireCount + 1];
    if (!GuestPointer(names) || count > kMaxTires) return tires;

    std::set<uint16_t> keys;
    for (uint32_t id = kShippedTires; id < count; ++id) {
        const uint32_t text = ReadGuestU32(base, names + id * 4);
        if (!GuestPointer(text)) continue;
        const char* host = reinterpret_cast<const char*>(base + text);
        const std::string name = Lower(std::string_view(host, std::find(host, host + kMaxName, '\0')));
        // A bike tire does not go on a car.
        if (name.empty() || name.starts_with("tir_bike") || name.starts_with("tir_streetbike"))
            continue;
        const uint16_t key = Key(name);
        if (!keys.insert(key).second) continue;  // the first of two names that collide
        std::string label;
        {
            std::lock_guard lock(g_mutex);
            const auto found = g_labels.find(name);
            if (found != g_labels.end()) label = found->second;
        }
        tires.push_back(Tire{key, id, label.empty() ? DefaultLabel(name) : label});
    }
    return tires;
}

}  // namespace larecomp::tire_choice

#ifndef REXGLUE_HAS_XEO3_TARGET
REX_EXTERN(__imp__rex_sub_82353488);
REX_EXTERN(rex_sub_823738A8);
REX_EXTERN(rex_sub_82373910);
REX_EXTERN(rex_sub_82377B68);

namespace {

constexpr uint32_t kModelVehicle = 20;
constexpr uint32_t kVehicleConfig = 132;
constexpr uint32_t kModelTireId = 5976;
constexpr uint32_t kModelWheelDrawable = 1060;
constexpr uint32_t kWheelManagerGlobal = 0x8288E010u;
constexpr uint32_t kManagerTireCount = 12;
constexpr uint32_t kShippedCarTire = 0;

// The brand byte of the config, and the brand the model shows now.
constexpr uint32_t kConfigBrand = 0x845;
constexpr uint32_t kModelBrand = 5984;
// The catalog's brands: their names, and the table from brand to tire with its
// u16 count.
constexpr uint32_t kCatalogBrandNames = 72;
constexpr uint32_t kCatalogBrandTires = 88;
constexpr uint32_t kCatalogBrandCount = 92;

// The game's own routine reads the brand from the config and looks it up in the
// catalog without checking it. For one past the end, the config holds a brand
// the catalog has while that routine runs; the car keeps its choice.
void SetBrandTire(PPCContext& ctx, uint8_t* base) {
    const uint32_t model = ctx.r3.u32;
    const uint32_t vehicle = ReadGuestU32(base, model + kModelVehicle);
    const uint32_t config = vehicle ? ReadGuestU32(base, vehicle + kVehicleConfig) : 0;
    const uint32_t catalog = ReadGuestU32(base, larecomp::tire_choice::kCatalogPtr);
    if (!config || !larecomp::tire_choice::GuestPointer(catalog) ||
        !larecomp::tire_choice::GuestPointer(ReadGuestU32(base, catalog + kCatalogBrandTires))) {
        __imp__rex_sub_82353488(ctx, base);
        return;
    }
    const uint32_t count = (uint32_t(base[catalog + kCatalogBrandCount]) << 8) |
                           base[catalog + kCatalogBrandCount + 1];
    const uint8_t brand = base[config + kConfigBrand];
    const uint32_t shown = mc::modloader::rules::BrandInCatalog(
        brand, count, ReadGuestU32(base, model + kModelBrand));
    if (shown == brand) {
        __imp__rex_sub_82353488(ctx, base);
        return;
    }
    static std::mutex mutex;
    static std::set<uint8_t> said;
    {
        const std::lock_guard lock(mutex);
        if (said.insert(brand).second) {
            MC_WARN("[mods] tire brand {} is not in the catalog ({} brands: a wheel list or a "
                    "tire menu of a mod does not match), showing brand {}",
                    brand, count, shown);
        }
    }
    base[config + kConfigBrand] = static_cast<uint8_t>(shown);
    __imp__rex_sub_82353488(ctx, base);
    base[config + kConfigBrand] = brand;
}

}  // namespace

// Sets the tire the model wears (model+5976) from the brand the config picks.
extern "C" REX_FUNC(rex_sub_82353488) {
    namespace tc = larecomp::tire_choice;

    const uint32_t model = ctx.r3.u32;
    SetBrandTire(ctx, base);

    const uint32_t vehicle = ReadGuestU32(base, model + kModelVehicle);
    if (!vehicle) return;
    const uint32_t config = ReadGuestU32(base, vehicle + kVehicleConfig);
    if (!config) return;
    const uint16_t choice = static_cast<uint16_t>((base[config + tc::kConfigOffset] << 8) |
                                                  base[config + tc::kConfigOffset + 1]);
    if (choice == tc::kRegular) return;

    const uint32_t current = ReadGuestU32(base, model + kModelTireId);
    if (current != kShippedCarTire) return;
    const uint32_t manager = ReadGuestU32(base, kWheelManagerGlobal);
    if (!manager) return;

    const std::vector<tc::Tire> tires = tc::Installed(base);
    const auto found = std::find_if(tires.begin(), tires.end(),
                                    [&](const tc::Tire& tire) { return tire.key == choice; });
    if (found == tires.end() || found->id >= ReadGuestU32(base, manager + kManagerTireCount))
        return;

    ctx.r3.u64 = manager;
    ctx.r4.u64 = current;
    rex_sub_82373910(ctx, base);
    ctx.r3.u64 = manager;
    ctx.r4.u64 = found->id;
    rex_sub_823738A8(ctx, base);
    WriteGuestU32(base, model + kModelTireId, found->id);
    const uint32_t wheels = ReadGuestU32(base, model + kModelWheelDrawable);
    if (wheels) {
        ctx.r3.u64 = wheels;
        rex_sub_82377B68(ctx, base);
    }
    MC_INFO("[tire-choice] model 0x{:08X}: {} (tire {})", model, found->label, found->id);
}
#endif  // REXGLUE_HAS_XEO3_TARGET

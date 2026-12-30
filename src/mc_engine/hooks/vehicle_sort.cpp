// Y in the garage's "manage ride" list goes through the orders of
// vehicle_sort_rules.h. Only what the screen shows moves: the save keeps every
// car in its slot, and the pause menu and Rate My Ride lists are as the game
// makes them.
//
// The game takes the list's row as the owned slot. While an order is on, the row
// is turned into its slot at each point of this screen that does so:
//
//   sub_826A7170  ListOwnedVehicles: the car of each row, and which row is the
//                 current car's.
//   sub_826A7708  LoadVehicle (A). The movie's cur_Selection stays the row.
//   sub_826A7D58  UpdatePerformanceVariablesForUnloadedVehicle: bars and damage.
//   sub_826AB520  RefreshManageVehicle: the car's picture.
//   sub_826A98E0  FinishVehicleSale (X, then yes).
//
// CheckOKVehicleSale only counts the cars, so it needs nothing.
//
// The footer's prompts are set by sub_8220F040 (setPrompt 151: accept, back,
// sell); two more entries, Y with the order's name and RENAME, go in before the
// list of them is handed to the prompt widget (sub_8262FFE0).
//
// RENAME is Start on a pad and the menus' Select key on the keyboard (Tab; the
// keyboard has no Start while a menu is up). It opens vehicle_rename_ui.cpp's
// window and the typed name goes into the car's record.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include "larecomp_guest.h"
#include <rex/kernel/title_runtime.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "hooks_internal.h"
#include "larecomp_log.h"
#include "mc_engine/menus/menu_items.h"
#include "mc_engine/input/input_state.h"
#include "owned_cars.h"
#include "settings/larecomp_settings.h"
#include "vehicle_rename_rules.h"
#include "vehicle_rename_ui.h"
#include "vehicle_sort_rules.h"

REX_EXTERN(__imp__rex_sub_821FA230);  // mcUIManager::FindElement(name)
REX_EXTERN(__imp__rex_sub_8220F040);  // game.setPrompt
REX_EXTERN(__imp__rex_sub_8262FFE0);  // prompt widget: (this, entries, count)
REX_EXTERN(__imp__rex_sub_8238EFE8);  // CarConfig performance rating (f1)
REX_EXTERN(__imp__rex_sub_8238F6B0);  // CarConfig class, 0 = A
REX_EXTERN(__imp__rex_sub_8238F1E8);  // CarConfig model index
REX_EXTERN(__imp__rex_sub_82396110);  // model is group 4
REX_EXTERN(__imp__rex_sub_82396130);  // model is group 3
REX_EXTERN(__imp__rex_sub_82396158);  // model is group 2
REX_EXTERN(__imp__rex_sub_82387B90);  // LocalOptions
REX_EXTERN(__imp__rex_sub_822A3998);  // (players, index): the local player
REX_EXTERN(rex_sub_826A7170);         // ListOwnedVehicles, with its wrapper
REX_EXTERN(rex_sub_8220F040);
REX_EXTERN(rex_sub_826A7D58);         // the highlighted car's bars and damage
REX_EXTERN(rex_sub_82213B80);         // stream a picture: (manager, slot, name)

namespace {

constexpr uint32_t kStrManageRide = 0x820B9FA4;  // "GarageManageRide"
constexpr uint32_t kStrSellRide = 0x8201D358;    // "G_SellRide"
constexpr uint32_t kModelTablePtr = 0x828CD0A8;  // 104 bytes per model
constexpr uint32_t kUiManagerPtr = 0x8286D804;
constexpr uint32_t kManageRidePicture = 15;  // RefreshManageVehicle's slot
constexpr uint32_t kProfileCount = 1340;
constexpr uint32_t kProfileCurrent = 1344;
constexpr uint32_t kProfileDirty = 254032;
constexpr uint32_t kPlayersPtr = 0x82874374;
constexpr uint32_t kIconStart = 9;
constexpr uint32_t kIconSelect = 10;
constexpr uint32_t kConfigName = 8141;
constexpr uint32_t kPromptManageRide = 151;
constexpr uint32_t kIconY = 4;
constexpr uint32_t kListRender = 0xB8;  // list vtable: draw its rows again
constexpr uint32_t kListRow = 12;       // the highlighted row (vfunc +336 reads it)

// vhsm state and FlashNavigator fields (photo_album.cpp).
constexpr uint32_t kStateFlags = 16;
constexpr uint32_t kStateName = 20;
constexpr uint32_t kStateActive = 0x80;
constexpr uint32_t kNavLayerCount = 263992;

// All of this is touched by the game's UI thread only.
std::vector<uint32_t> g_order;  // row -> slot; empty = the game's own indices
uint32_t g_state = 0;           // the manage-ride list, once it listed
uint32_t g_garage = 0;          // mcGarage, for listing again
uint32_t g_prompt_owner = 0;    // setPrompt's object
bool g_listing = false;         // inside ListOwnedVehicles for that list
uint32_t g_keys = 0;            // guest copies of the label keys, 16 bytes each
int32_t g_keep_row = -1;        // listing again for Y: the row the cursor stays on
uint32_t g_picture_name = 0;    // guest buffer for "mr_<model>"
int32_t g_keep_slot = -1;       // listing again after a rename: follow that car
uint32_t g_machine = 0;         // the statechart, as the last event had it
int32_t g_rename_slot = -1;     // the car the rename window is for
std::string g_rename_was;       // and the name it had

vehicle_sort::Mode CurrentMode() {
    return vehicle_sort::ModeFromValue(larecomp::settings::garage_vehicle_sort.Get());
}

uint32_t FindElement(PPCContext& ctx, uint8_t* base, uint32_t name) {
    const PPCContext saved = ctx;
    ctx.r3.u64 = name;
    __imp__rex_sub_821FA230(ctx, base);
    const uint32_t found = ctx.r3.u32;
    ctx = saved;
    return found;
}

template <typename Fn>
uint32_t Ask(PPCContext& ctx, uint8_t* base, Fn fn, uint32_t arg) {
    ctx.r3.u64 = arg;
    fn(ctx, base);
    return ctx.r3.u32;
}

std::vector<vehicle_sort::Car> ReadCars(PPCContext& ctx, uint8_t* base) {
    const PPCContext saved = ctx;
    __imp__rex_sub_82387B90(ctx, base);
    const uint32_t count = ReadGuestU32(base, ctx.r3.u32 + kProfileCount);
    std::vector<vehicle_sort::Car> cars;
    if (count <= owned_cars::kMaxCap) cars.reserve(count);
    for (uint32_t slot = 0; count <= owned_cars::kMaxCap && slot < count; ++slot) {
        const uint32_t rec = owned_cars::CarAddress(slot);
        if (!rec) break;
        vehicle_sort::Car car;
        const char* name = reinterpret_cast<const char*>(base + rec + kConfigName);
        car.name.assign(name, strnlen(name, 64));

        ctx.r3.u64 = rec;
        __imp__rex_sub_8238EFE8(ctx, base);
        car.rating = static_cast<float>(ctx.f1.f64);
        car.perf_class = int32_t(Ask(ctx, base, __imp__rex_sub_8238F6B0, rec));

        const int32_t model = int32_t(Ask(ctx, base, __imp__rex_sub_8238F1E8, rec));
        const uint32_t table = ReadGuestU32(base, kModelTablePtr);
        if (model >= 0 && table) {
            const uint32_t entry = table + 104u * uint32_t(model);
            car.group = (Ask(ctx, base, __imp__rex_sub_82396110, entry) & 0xFF)   ? 4
                        : (Ask(ctx, base, __imp__rex_sub_82396130, entry) & 0xFF) ? 3
                        : (Ask(ctx, base, __imp__rex_sub_82396158, entry) & 0xFF) ? 2
                                                                                  : 1;
            car.type = ReadGuestU32(base, entry + 24);
        }
        cars.push_back(std::move(car));
    }
    ctx = saved;
    return cars;
}

constexpr uint32_t kRenameLabel = uint32_t(vehicle_sort::Mode::kCount);

// A footer label's string-table key, with the text put in the table: the orders'
// names, then RENAME.
uint32_t LabelKey(uint8_t* base, uint32_t index) {
    if (!g_keys) {
        auto* memory = larecomp::guest::AddressSpace();
        g_keys = memory ? memory->SystemHeapAlloc(16 * (kRenameLabel + 1), 16) : 0;
        if (!g_keys) return 0;
    }
    const uint32_t key = g_keys + 16 * index;
    char name[16] = {};
    std::snprintf(name, sizeof(name), "LAR_SORT_%u", index);
    std::memcpy(base + key, name, sizeof(name));
    // Every time: a language switch rebuilds the table.
    mcla_menu::SetGameText(name, index == kRenameLabel ? "RENAME" : vehicle_sort::kLabels[index]);
    return key;
}

bool ManageRideInFront(const uint8_t* base, uint32_t machine) {
    if (!g_state || !g_garage) return false;
    if (!(ReadGuestU32(base, g_state + kStateFlags) & kStateActive)) return false;
    const uint32_t id = ReadGuestU32(base, g_state + kStateName);
    if (!id || std::strcmp(reinterpret_cast<const char*>(base + id), "GarageManageRide") != 0)
        return false;
    // A message box over the list (the sale's yes/no) takes the input.
    return ReadGuestU32(base, machine - 4 + kNavLayerCount) == 0;
}

// The game fills the right panel's bars and picture when the cursor moves. After
// Y the cursor stays and the car under it is another, so ask for both here.
void RefreshPanel(PPCContext& ctx, uint8_t* base) {
    const uint32_t row = ReadGuestU32(base, g_state + kListRow);
    const uint32_t rec = owned_cars::CarAddress(vehicle_sort::SlotOfRow(g_order, row));
    if (!rec) return;

    const PPCContext saved = ctx;
    ctx.r3.u64 = g_garage;
    ctx.r4.u64 = 0;  // the manage-ride list, not the showroom
    rex_sub_826A7D58(ctx, base);
    ctx = saved;

    const int32_t model = int32_t(Ask(ctx, base, __imp__rex_sub_8238F1E8, rec));
    ctx = saved;
    const uint32_t table = ReadGuestU32(base, kModelTablePtr);
    const uint32_t ui = ReadGuestU32(base, kUiManagerPtr);
    if (model < 0 || !table || !ui) return;
    const uint32_t model_name = ReadGuestU32(base, table + 104u * uint32_t(model));
    if (!model_name) return;
    if (!g_picture_name) {
        auto* memory = larecomp::guest::AddressSpace();
        g_picture_name = memory ? memory->SystemHeapAlloc(64, 16) : 0;
        if (!g_picture_name) return;
    }
    std::snprintf(reinterpret_cast<char*>(base + g_picture_name), 64, "mr_%s",
                  reinterpret_cast<const char*>(base + model_name));
    ctx.r3.u64 = ReadGuestU32(base, ui + 0x38);
    ctx.r4.u64 = kManageRidePicture;
    ctx.r5.u64 = g_picture_name;
    rex_sub_82213B80(ctx, base);
    ctx = saved;
}

void Relist(PPCContext& ctx, uint8_t* base);

std::string NameAt(const uint8_t* base, uint32_t rec) {
    const char* name = reinterpret_cast<const char*>(base + rec + kConfigName);
    return std::string(name, strnlen(name, vehicle_rename::kNameBytes - 1));
}

void WriteName(uint8_t* base, uint32_t rec, const std::string& name) {
    char field[vehicle_rename::kNameBytes] = {};
    std::memcpy(field, name.data(), std::min(name.size(), sizeof(field) - 1));
    std::memcpy(base + rec + kConfigName, field, sizeof(field));
}

void AskNewName(const uint8_t* base) {
    const uint32_t row = ReadGuestU32(base, g_state + kListRow);
    const uint32_t slot = vehicle_sort::SlotOfRow(g_order, row);
    const uint32_t rec = slot < owned_cars::kMaxCap ? owned_cars::CarAddress(slot) : 0;
    if (!rec) return;
    g_rename_slot = int32_t(slot);
    g_rename_was = NameAt(base, rec);
    larecomp::OpenVehicleRename(g_rename_was);
}

// The current car also has a live config, which the game copies over its slot
// (ListOwnedVehicles does); it takes the name too.
void RenameCar(PPCContext& ctx, uint8_t* base, const std::string& name) {
    const uint32_t slot = uint32_t(g_rename_slot);
    g_rename_slot = -1;
    const uint32_t rec = owned_cars::CarAddress(slot);
    if (!rec || NameAt(base, rec) != g_rename_was) return;  // no longer that car

    const PPCContext saved = ctx;
    __imp__rex_sub_82387B90(ctx, base);
    const uint32_t profile = ctx.r3.u32;
    ctx = saved;
    if (!profile) return;

    uint32_t live = 0;
    if (ReadGuestU32(base, profile + kProfileCurrent) == slot) {
        ctx.r3.u64 = ReadGuestU32(base, kPlayersPtr);
        ctx.r4.u64 = 0;
        __imp__rex_sub_822A3998(ctx, base);
        const uint32_t player = ctx.r3.u32;
        ctx = saved;
        const uint32_t vehicle = player ? ReadGuestU32(base, player + 48) : 0;
        live = vehicle ? ReadGuestU32(base, vehicle + 132) : 0;
    }

    WriteName(base, rec, name);
    if (live && NameAt(base, live) == g_rename_was) WriteName(base, live, name);
    base[profile + kProfileDirty] = 1;
    LARECOMP_APP_INFO("[vehicle-rename] slot {}: \"{}\" is now \"{}\"", slot, g_rename_was, name);

    g_keep_slot = int32_t(slot);
    if (ManageRideInFront(base, g_machine)) Relist(ctx, base);
}

void NextOrder(PPCContext& ctx, uint8_t* base) {
    const vehicle_sort::Mode mode = vehicle_sort::Next(CurrentMode());
    (void)larecomp::settings::garage_vehicle_sort.Set(int32_t(mode));

    Relist(ctx, base);

    LARECOMP_APP_INFO("[vehicle-sort] {}", vehicle_sort::kLabels[int(mode)]);
}

// The list drawn again. That would put the cursor on the current car's row; it
// stays where the player left it, or goes with the car in `g_keep_slot`.
void Relist(PPCContext& ctx, uint8_t* base) {
    const PPCContext saved = ctx;
    // The footer set again: it carries the order's name, and setPrompt is what
    // tells the movie to read its rows again (without it a new name shows only
    // after the cursor moves).
    if (g_prompt_owner) {
        ctx.r3.u64 = g_prompt_owner;
        ctx.r4.u64 = kPromptManageRide;
        rex_sub_8220F040(ctx, base);
        ctx = saved;
    }
    g_keep_row = int32_t(ReadGuestU32(base, g_state + kListRow));
    ctx.r3.u64 = g_garage;
    ctx.r4.u64 = g_state;
    ctx.r5.u64 = 0;
    rex_sub_826A7170(ctx, base);
    ctx = saved;
    g_keep_row = -1;
    g_keep_slot = -1;

    const uint32_t vtable = ReadGuestU32(base, g_state);
    auto* runtime = REX_RUNTIME();
    PPCFunc* render =
        runtime ? runtime->FindFunction(ReadGuestU32(base, vtable + kListRender)).value_or(nullptr)
                : nullptr;
    if (render) {
        ctx.r3.u64 = g_state;
        ctx.r4.u64 = 0;
        render(ctx, base);
        ctx = saved;
    }
    RefreshPanel(ctx, base);
}

bool OurList(uint32_t state) { return state && state == g_state; }

void ToSlot(PPCRegister& r) {
    r.u64 = vehicle_sort::SlotOfRow(g_order, r.u32);
}

}  // namespace

// owned_cars_ui.cpp's wrapper of ListOwnedVehicles calls these around the game's.
void VehicleSortBeginList(PPCContext& ctx, uint8_t* base) {
    const uint32_t garage = ctx.r3.u32;
    const uint32_t list = ctx.r4.u32;
    g_listing = false;
    if (list != FindElement(ctx, base, kStrManageRide)) return;  // Rate My Ride's list
    g_garage = garage;
    g_state = list;
    g_listing = true;
    const vehicle_sort::Mode mode = CurrentMode();
    if (mode == vehicle_sort::Mode::kGarage) {
        g_order.clear();
        return;
    }
    g_order = vehicle_sort::Order(ReadCars(ctx, base), mode);
}

void VehicleSortEndList() { g_listing = false; }

// photo_album.cpp's hook of the statechart dispatch, channel 0:
// (machine, event object, priority, &index, channel).
void VehicleSortOnEvent(PPCContext& ctx, uint8_t* base) {
    const uint32_t machine = ctx.r3.u32;
    const uint32_t obj = ctx.r4.u32;
    if (!obj || larecomp::VehicleRenameCapturesInput() || !ManageRideInFront(base, machine)) return;
    g_machine = machine;
    const uint32_t name = ReadGuestU32(base, obj + 4);
    const uint32_t table = ReadGuestU32(base, obj + 12);
    const uint32_t index = ReadGuestU32(base, ctx.r6.u32) & 0xFFFFu;
    if (!name || !table || index >= 128) return;
    const uint32_t event = ReadGuestU32(base, table + 4 * index);
    if (!event || std::strcmp(reinterpret_cast<const char*>(base + name), "uinput") != 0) return;
    const char* button = reinterpret_cast<const char*>(base + event);
    if (std::strcmp(button, "y_pressed") == 0) {
        NextOrder(ctx, base);
    } else if (std::strcmp(button, "start_pressed") == 0 ||
               std::strcmp(button, "select_pressed") == 0) {
        AskNewName(base);
    }
}

// swf_dom.cpp's wrapper of mcUIManager::Update, once a frame.
void VehicleSortTick(PPCContext& ctx, uint8_t* base) {
    if (g_rename_slot < 0) return;
    std::string name;
    if (larecomp::TakeVehicleRename(name)) {
        RenameCar(ctx, base, name);
    }
}

extern "C" REX_FUNC(rex_sub_8220F040) {
    if (ctx.r4.u32 == kPromptManageRide) g_prompt_owner = ctx.r3.u32;
    TaillightPromptBegin(ctx);
    __imp__rex_sub_8220F040(ctx, base);
    TaillightPromptEnd();
}

// entries = {icon, key} pairs; setPrompt 151 hands over accept, back and sell.
extern "C" REX_FUNC(rex_sub_8262FFE0) {
    PhotoStillPrompts(ctx, base);
    TaillightPrompts(ctx, base);
    const uint32_t entries = ctx.r4.u32;
    if (ctx.r5.u32 == 3 && entries && ReadGuestU32(base, entries + 20) == kStrSellRide) {
        const uint32_t widget = ctx.r3.u32;
        const PPCContext saved = ctx;
        const uint32_t key = LabelKey(base, uint32_t(CurrentMode()));
        const uint32_t rename = LabelKey(base, kRenameLabel);
        ctx = saved;
        if (key && rename) {
            const bool keyboard = larecomp::input::ActiveInput() ==
                                  larecomp::input::InputDevice::KeyboardMouse;
            ctx.r3.u64 = widget;
            WriteGuestU32(base, entries + 24, kIconY);
            WriteGuestU32(base, entries + 28, key);
            WriteGuestU32(base, entries + 32, keyboard ? kIconSelect : kIconStart);
            WriteGuestU32(base, entries + 36, rename);
            ctx.r5.u64 = 5;
        }
    }
    __imp__rex_sub_8262FFE0(ctx, base);
}

// --- midasm hooks (larecomp_config.toml) -------------------------------------

// ListOwnedVehicles, before word read from r1+arg into r3: r15 = the row, r30 = its CarConfig
// and r29 = the config's name.
void VehicleSort_826A7378(PPCRegister& r15, PPCRegister& r29, PPCRegister& r30) {
    if (!g_listing || g_order.empty()) return;
    const uint32_t rec = owned_cars::CarAddress(vehicle_sort::SlotOfRow(g_order, r15.u32));
    if (!rec) return;
    r30.u64 = rec;
    r29.u64 = rec + kConfigName;
}

// The two word read from 0x540 into r11 there: the current slot, compared with the row. The
// first marks the current car's row; the second picks the row to put the cursor on.
void VehicleSort_826A73B0(PPCRegister& r11) {
    if (g_listing) r11.u64 = vehicle_sort::RowOfSlot(g_order, r11.u32);
}
void VehicleSort_826A7670(PPCRegister& r11) {
    if (!g_listing) return;
    if (g_keep_slot >= 0) r11.u64 = vehicle_sort::RowOfSlot(g_order, uint32_t(g_keep_slot));
    else if (g_keep_row >= 0) r11.u64 = uint32_t(g_keep_row);
    else r11.u64 = vehicle_sort::RowOfSlot(g_order, r11.u32);
}

// LoadVehicle's manage-ride branch, after cur_Selection took the row.
void VehicleSort_826A77A0(PPCRegister& r30) { ToSlot(r30); }

// UpdatePerformanceVariablesForUnloadedVehicle's manage-ride branch.
void VehicleSort_826A7DEC(PPCRegister& r22) { ToSlot(r22); }

// FinishVehicleSale: r28 = the list.
void VehicleSort_826A9908(PPCRegister& r26, PPCRegister& r28) {
    if (OurList(r28.u32)) ToSlot(r26);
}

// RefreshManageVehicle (the picture): r29 = the list.
void VehicleSort_826AE7D8(PPCRegister& r31, PPCRegister& r29) {
    if (OurList(r29.u32)) ToSlot(r31);
}

#else  // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.
#include <rex/ppc/context.h>

void VehicleSortBeginList(PPCContext&, uint8_t*) {}
void VehicleSortEndList() {}
void VehicleSortOnEvent(PPCContext&, uint8_t*) {}
void VehicleSortTick(PPCContext&, uint8_t*) {}
void VehicleSort_826A7378(PPCRegister&, PPCRegister&, PPCRegister&) {}
void VehicleSort_826A73B0(PPCRegister&) {}
void VehicleSort_826A7670(PPCRegister&) {}
void VehicleSort_826A77A0(PPCRegister&) {}
void VehicleSort_826A7DEC(PPCRegister&) {}
void VehicleSort_826A9908(PPCRegister&, PPCRegister&) {}
void VehicleSort_826AE7D8(PPCRegister&, PPCRegister&) {}

#endif  // REXGLUE_HAS_XEO3_TARGET

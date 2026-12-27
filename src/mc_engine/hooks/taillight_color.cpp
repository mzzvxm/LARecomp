//
// TAILLIGHTS and HEADLIGHTS in the garage's paint shop: the color of the car's rear and front lamps.
//
// A car's config (mcCarConfig, the .xcc) holds one record per lamp kind from +0x230: 19 records of 48 bytes, in the order of the game's kind names (brake light, taillight,
// turn signal, headlight, ...):
//   +0x00  vec4  the lamp's base tint (an HDR multiplier)
//   +0x10  vec4  the lamp's lit color
//   +0x20  int   which signal switches it on
//   +0x24  12 bytes of padding: zero, or leftover garbage on some cars
//
// The config of each owned car is in the save, and the game copies all 19 records with it (sub_823934E8), so a color written here belongs to the car like its paint does.
//
// The shader shows the unlit lens with the lit color alone and the lit lamp with the lit color times the base tint. The tint is not neutral on every car (the GT-R's third
// brake lamp has a tenth of the red of its other channels, its brake lamp four times as much), so a picked color is written as it is and the tint is made neutral, at the
// value it has in the factory color's strongest channel: white is white both ways, and each lamp keeps its factory brightness.
//
// The 12 bytes of padding keep what was replaced (Picked tells that apart from what was there before):
//   +0x24  the factory lit color, as ARGB with alpha 0xFF
//   +0x28  the factory tint of the two channels other than the strongest
//
// The menu is the game's own color row. For each of the two, AmendPaintMenu adds two states to tune/ui/garage/paint.sc.xml, built like the neon color rows of colors.sc.xml,
// under a color id the game does not use. A swatch takes X (edit the color slot, in the game's picker) and Y (reset the slot) as the neon swatches do. The game's handlers ignore an unknown id,
// so the ones that matter are overridden for it:
//   sub_826A33E0  garage.MatchMiscColor(id): shows the car's color on the row
//   sub_82699A58  garage.SetMiscColor(id) and ResetMiscColor(id): take the color from the state's fs_color
//   sub_826A3280  garage.RememberMiscColor(id): which swatch the picker writes back to
//   sub_826A0DA8  garage.MatchPickerToMiscColor(): the picker starts at the car's color
//   sub_826A3BE8, sub_826A4088, sub_826A43D0  the picker's hue, saturation and brightness: the car follows while it is edited
//
// The footer under the closed row also names Y. The row asks for a prompt id of its own, which vehicle_sort.cpp's wrappers of game.setPrompt turn into the game's color row
// prompts (115: back, change color) plus that entry.
//

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>

#include "hooks_internal.h"
#include "mc_engine/decals/decals.h"
#include "livery_input.h"
#include "larecomp_guest.h"
#include "mc_engine/menus/pause_menu.h"

REX_EXTERN(__imp__rex_sub_826A33E0);
REX_EXTERN(__imp__rex_sub_82699A58);
REX_EXTERN(__imp__rex_sub_826A3280);
REX_EXTERN(__imp__rex_sub_826A0DA8);
REX_EXTERN(__imp__rex_sub_826A1110);
REX_EXTERN(__imp__rex_sub_826A0B48);
REX_EXTERN(__imp__rex_sub_826A3BE8);
REX_EXTERN(__imp__rex_sub_826A4088);
REX_EXTERN(__imp__rex_sub_826A43D0);

namespace {

constexpr uint32_t kPromptId = 190;      // the closed row's footer; unused by the game
constexpr uint32_t kColorRowPrompt = 115;
constexpr uint32_t kIconY = 4;           // the prompt widget's button icons

constexpr uint32_t kFindState = 0x821FA230;      // (name) -> menu state
constexpr uint32_t kStateData = 0x8268DA78;      // (state, name, 0) -> {type, value}
constexpr uint32_t kGarageCtxFn = 0x822A3998;    // (*kGarageCtxGlobal, 0) -> +48 is the car in the garage
constexpr uint32_t kGarageCtxGlobal = 0x82874374;
constexpr uint32_t kReadPicker = 0x826A1F50;     // (garage, float4*) -> the picker's color as RGB
constexpr uint32_t kVehicle_Config = 132;
constexpr uint32_t kCfg_Lamps = 0x230;
constexpr uint32_t kLampStride = 0x30;
constexpr uint32_t kLamp_Color = 0x10;
constexpr uint32_t kLamp_Kept = 0x24;   // factory lit color
constexpr uint32_t kLamp_Tint = 0x28;   // factory tint, two channels
// A paint shop row and the lamps it colors. The first lamp is the one whose color the row shows.
struct Row {
    uint32_t color_id;    // unused by the game's color rows (2..21)
    uint32_t factory_id;  // Y on the closed row
    uint32_t cancel_id;   // B in the picker: the color it was opened with
    const char* label_key;
    const char* label;
    const char* name;  // of its states: <name>_Closed, _Open, _Picker
    uint32_t lamps[4];
    uint32_t lamp_count;
};

// Brake light, taillight, third brake light and red reflector (the unlit red part of many rear clusters); headlight and high beam.
constexpr Row kRows[] = {
    {22, 23, 24, "RxTailColor", "TAILLIGHTS", "RxTail", {0, 1, 9, 12}, 4},
    {25, 26, 27, "RxHeadColor", "HEADLIGHTS", "RxHead", {3, 4}, 2},
};

const Row* RowOfColor(uint32_t id) {
    for (const Row& row : kRows)
        if (id == row.color_id) return &row;
    return nullptr;
}

// The garage menu object, as the command handlers receive it.
constexpr uint32_t kGarage_ColorId = 39356;     // garage.SetColorToModify
constexpr uint32_t kGarage_SlotState = 57664;   // the swatch being edited in the picker
constexpr uint32_t kGarage_SlotIndex = 57668;   // and its place among the 40
constexpr uint32_t kState_ChildVfunc = 336;     // state -> index of the current child
constexpr uint32_t kNeonColorId = 20;
constexpr uint32_t kCfg_NeonColor = 0x50;

uint32_t g_picker_entry = 0;  // ARGB the picker was opened with (guest thread only)

template <typename... Args>
uint32_t CallGuest(uint32_t address, Args... args) {
    auto* rt = REX_RUNTIME();
    PPCFunc* fn = rt ? rt->FindFunction(address).value_or(nullptr) : nullptr;
    return fn ? larecomp::guest::Call<uint32_t>(fn, args...) : 0;
}

constexpr uint32_t kRowCount = uint32_t(std::size(kRows));

struct GuestStrings {
    uint32_t fs_color = 0, stock = 0;
    uint32_t closed[kRowCount] = {}, open[kRowCount] = {};
};

const GuestStrings& Strings(uint8_t* base) {
    static const GuestStrings strings = [base] {
        GuestStrings s;
        auto* memory = larecomp::guest::AddressSpace();
        const uint32_t block = memory ? memory->SystemHeapAlloc(32 + kRowCount * 48, 0x10) : 0;
        if (!block) return s;
        auto put = [&](uint32_t offset, const std::string& text) {
            std::memcpy(base + block + offset, text.c_str(), text.size() + 1);
            return block + offset;
        };
        s.fs_color = put(0, "fs_color");
        s.stock = put(16, "RxTailStock");
        for (uint32_t i = 0; i < kRowCount; ++i) {
            s.closed[i] = put(32 + i * 48, std::string(kRows[i].name) + "_Closed");
            s.open[i] = put(56 + i * 48, std::string(kRows[i].name) + "_Open");
        }
        return s;
    }();
    return strings;
}

uint32_t GarageCarConfig(uint8_t* base, uint32_t* entity = nullptr) {
    const uint32_t ctx = ReadGuestU32(base, kGarageCtxGlobal);
    const uint32_t obj = ctx ? CallGuest(kGarageCtxFn, ctx, 0u) : 0;
    const uint32_t vehicle = obj ? ReadGuestU32(base, obj + 48) : 0;
    if (entity) *entity = vehicle;
    return vehicle ? ReadGuestU32(base, vehicle + kVehicle_Config) : 0;
}

uint32_t Lamp(uint32_t config, uint32_t kind) { return config + kCfg_Lamps + kind * kLampStride; }

float Level(const float color[3]) { return std::max({color[0], color[1], color[2]}); }

int Strongest(const float color[3]) { return int(std::max_element(color, color + 3) - color); }

bool Picked(const uint8_t* base, uint32_t lamp) {
    if ((ReadGuestU32(base, lamp + kLamp_Kept) >> 24) != 0xFF) return false;
    // Leftover padding can start with 0xFF too; it does not carry two sane tint values after it.
    for (int i = 0; i < 2; ++i) {
        const float tint = ReadGuestF32(base, lamp + kLamp_Tint + 4 * i);
        if (!(tint >= 0.0f && tint <= 64.0f)) return false;
    }
    return true;
}

// The factory lit color of a lamp: the kept copy, or the lamp's own when nothing was picked yet.
void Factory(const uint8_t* base, uint32_t lamp, float out[3]) {
    const bool kept = Picked(base, lamp);
    const uint32_t argb = ReadGuestU32(base, lamp + kLamp_Kept);
    for (int c = 0; c < 3; ++c)
        out[c] = kept ? float((argb >> (16 - 8 * c)) & 0xFF) / 255.0f : ReadGuestF32(base, lamp + kLamp_Color + 4 * c);
}

// A lamp color as the ARGB the menu shows: the hue at full level.
uint32_t Display(const float color[3], float level) {
    uint32_t argb = 0xFF000000u;
    for (int c = 0; c < 3; ++c) {
        const float v = level > 0.0f ? std::clamp(color[c] / level, 0.0f, 1.0f) : 0.0f;
        argb |= uint32_t(std::lround(v * 255.0f)) << (16 - 8 * c);
    }
    return argb;
}

void RestoreFactory(uint8_t* base, const Row& row, uint32_t config) {
    for (uint32_t i = 0; i < row.lamp_count; ++i) {
        const uint32_t lamp = Lamp(config, row.lamps[i]);
        if (!Picked(base, lamp)) continue;
        float factory[3];
        Factory(base, lamp, factory);
        const int strong = Strongest(factory);
        for (int c = 0, kept = 0; c < 3; ++c) {
            WriteGuestF32(base, lamp + kLamp_Color + 4 * c, factory[c]);
            if (c != strong) WriteGuestU32(base, lamp + 4 * c, ReadGuestU32(base, lamp + kLamp_Tint + 4 * kept++));
        }
        for (int k = 0; k < 3; ++k) WriteGuestU32(base, lamp + kLamp_Kept + 4 * k, 0);
    }
}

uint32_t Current(const uint8_t* base, const Row& row, uint32_t config) {
    const uint32_t lamp = Lamp(config, row.lamps[0]);
    float factory[3], now[3];
    Factory(base, lamp, factory);
    for (int c = 0; c < 3; ++c) now[c] = ReadGuestF32(base, lamp + kLamp_Color + 4 * c);
    return Display(now, Level(factory));
}

void Pick(uint8_t* base, const Row& row, uint32_t config, uint32_t argb) {
    float lead[3];
    Factory(base, Lamp(config, row.lamps[0]), lead);
    // The factory color picked back (B after browsing the swatches) leaves the car untouched.
    if ((argb & 0xFFFFFFu) == (Display(lead, Level(lead)) & 0xFFFFFFu)) {
        RestoreFactory(base, row, config);
        return;
    }
    for (uint32_t i = 0; i < row.lamp_count; ++i) {
        const uint32_t lamp = Lamp(config, row.lamps[i]);
        float factory[3];
        Factory(base, lamp, factory);
        const int strong = Strongest(factory);
        if (!Picked(base, lamp)) {
            uint32_t packed = 0xFF000000u;
            for (int c = 0; c < 3; ++c) packed |= uint32_t(std::lround(std::clamp(factory[c], 0.0f, 1.0f) * 255.0f)) << (16 - 8 * c);
            WriteGuestU32(base, lamp + kLamp_Kept, packed);
            for (int c = 0, kept = 0; c < 3; ++c)
                if (c != strong) WriteGuestU32(base, lamp + kLamp_Tint + 4 * kept++, ReadGuestU32(base, lamp + 4 * c));
        }
        const uint32_t tint = ReadGuestU32(base, lamp + 4 * strong);
        const float level = Level(factory);
        for (int c = 0; c < 3; ++c) {
            WriteGuestU32(base, lamp + 4 * c, tint);
            WriteGuestF32(base, lamp + kLamp_Color + 4 * c, float((argb >> (16 - 8 * c)) & 0xFF) / 255.0f * level);
        }
    }
}

void ShowOnRow(uint8_t* base, const Row& row) {
    PauseMenuSetGameString(row.label_key, row.label);
    const uint32_t config = GarageCarConfig(base);
    if (!config) return;
    const uint32_t argb = Current(base, row, config);
    const GuestStrings& s = Strings(base);
    const size_t index = &row - kRows;
    for (const uint32_t name : {s.closed[index], s.open[index]}) {
        const uint32_t state = name ? CallGuest(kFindState, name) : 0;
        const uint32_t data = state ? CallGuest(kStateData, state, s.fs_color, 0u) : 0;
        if (!data) continue;
        WriteGuestU32(base, data, 1);
        WriteGuestU32(base, data + 4, argb);
    }
}

bool g_row_prompt = false;  // setPrompt is running for the closed row

// The picker moved: the car takes its color.
void FollowPicker(uint8_t* base, uint32_t garage) {
    const Row* row = RowOfColor(ReadGuestU32(base, garage + kGarage_ColorId));
    if (!row) return;
    const uint32_t config = GarageCarConfig(base);
    auto* memory = larecomp::guest::AddressSpace();
    static const uint32_t rgb = memory ? memory->SystemHeapAlloc(16, 0x10) : 0;
    if (!config || !rgb) return;
    CallGuest(kReadPicker, garage, rgb);
    float picked[3];
    for (int c = 0; c < 3; ++c) picked[c] = std::clamp(ReadGuestF32(base, rgb + 4 * c), 0.0f, 1.0f);
    Pick(base, *row, config, Display(picked, 1.0f));
}

// The closed and open states of one row.
std::string RowStates(const Row& row) {
    const std::string label = row.label_key;
    const std::string name = row.name;
    const std::string id = std::to_string(row.color_id);
    const auto hold = [](const char* a, const char* b) {
        std::string s;
        for (const char* event : {a, b}) s += std::string("<transition event=\"uinput.") + event + "\"></transition>\n";
        return s;
    };
    std::string rows =
        "\n<state id=\"" + name + "_Closed\" desc=\"" + label + "\">\n"
        "<onenter expr=\"game.setPrompt(" + std::to_string(kPromptId) + ")\"></onenter>\n"
        "<onenter expr=\"garage.SetColorToModify(" + id + ")\"></onenter>\n" +
        hold("right", "lAnalogRight") + hold("left", "lAnalogLeft") +
        "<transition event=\"uinput.action_pressed\">\n"
        "<action expr=\"game.playSound('UI_MENU_SELECT')\"></action>\n"
        "<action expr=\"simpleEnable(" + name + "_Open)\"></action>\n"
        "<action expr=\"goto(" + name + "_Open)\"></action>\n"
        "</transition>\n"
        "<transition event=\"uinput.y_pressed\">\n"
        "<action expr=\"game.playSound('UI_MENU_SELECT')\"></action>\n"
        "<action expr=\"garage.SetMiscColor(" + std::to_string(row.factory_id) + ")\"></action>\n"
        // The swatch keeps the old color until the menu changes state (moving the cursor does it), so the row is entered again.
        "<action expr=\"goto(" + name + "_Closed)\"></action>\n"
        "</transition>\n"
        "<data name=\"fs_type\" expr=\"30\"></data>\n"
        "<data name=\"fs_color\" expr=\"16711680\"></data>\n"
        "<state id=\"" + name + "_Dummy\"><onenter expr=\"disable(" + name + "_Open)\"></onenter></state>\n"
        "</state>\n"
        "<state id=\"" + name + "_Open\" desc=\"" + label + "\" type=\"Disabled\">\n"
        "<onenter expr=\"disable(" + name + "_Closed)\"></onenter>\n"
        "<onenter expr=\"garage.SetColorToModify(" + id + ")\"></onenter>\n"
        "<onenter expr=\"game.setPrompt(114)\"></onenter>\n" +
        hold("up", "lAnalogUp") + hold("down", "lAnalogDown") +
        "<transition event=\"uinput.action_pressed\">\n"
        "<action expr=\"game.playSound('GARAGE_PAINTJOB_MASTER')\"></action>\n"
        "<action expr=\"garage.MatchMiscColor(" + id + ")\"></action>\n"
        "<action expr=\"simpleEnable(" + name + "_Closed)\"></action>\n"
        "<action expr=\"goto(" + name + "_Closed)\"></action>\n"
        "</transition>\n"
        "<transition event=\"uinput.cancel_pressed\">\n"
        "<action expr=\"game.playSound('UI_MENU_BACK')\"></action>\n"
        "<action expr=\"garage.ResetMiscColor(" + id + ")\"></action>\n"
        "<action expr=\"simpleEnable(" + name + "_Closed)\"></action>\n"
        "<action expr=\"goto(" + name + "_Closed)\"></action>\n"
        "</transition>\n"
        "<data name=\"fs_type\" expr=\"31\"></data>\n"
        "<data name=\"fs_color\" expr=\"16711680\"></data>\n";
    // The 40 swatches. MatchStateColorsToSavegame paints them with the garage's palette.
    for (int i = 0; i < 40; ++i) {
        rows += "<state id=\"" + name + "_Open.s" + std::to_string(i) + "\">\n"
                "<transition event=\"uinput.x_pressed\">\n"
                "<action expr=\"game.playSound('UI_MENU_SELECT')\"></action>\n"
                "<action expr=\"garage.RememberMiscColor(" + id + ")\"></action>\n"
                "<action expr=\"goto(" + name + "_Picker)\"></action>\n"
                "</transition>\n"
                "<transition event=\"uinput.y_pressed\">\n"
                "<action expr=\"game.playSound('UI_MENU_SELECT')\"></action>\n"
                "<action expr=\"garage.RememberMiscColor(" + id + ")\"></action>\n"
                "<action expr=\"garage.ResetDefaultColor(2," + id + ")\"></action>\n"
                "</transition>\n"
                "<onenter expr=\"garage.SetMiscColor(" + id + ")\"></onenter>\n"
                "<data name=\"fs_color\" expr=\"16711680\"></data>\n"
                "</state>\n";
    }
    return rows + "</state>";
}

// Its color picker, a copy of the paint one beside it, on the misc color commands.
std::string PickerState(const Row& row) {
    const std::string name = row.name;
    const auto step = [](const char* event, const char* command) {
        return std::string("<transition event=\"uinput.") + event + "\"><action expr=\"garage." + command + "\"></action></transition>\n";
    };
    return
        "\n<state id=\"" + name + "_Picker\" desc=\"Color Picker\">\n"
        "<transition event=\"uinput.action_pressed\">\n"
        "<action expr=\"game.playSound('UI_MENU_SELECT')\"></action>\n"
        "<action expr=\"garage.SaveCustomColor(0)\"></action>\n"
        "<action expr=\"goto(PartColorMenu)\"></action>\n"
        "</transition>\n"
        "<transition event=\"uinput.cancel_pressed\">\n"
        "<action expr=\"game.playSound('UI_MENU_BACK')\"></action>\n"
        "<action expr=\"garage.SetMiscColor(" + std::to_string(row.cancel_id) + ")\"></action>\n"
        "<action expr=\"goto(PartColorMenu)\"></action>\n"
        "</transition>\n"
        "<onenter expr=\"game.setPrompt(116)\"></onenter>\n"
        "<onenter expr=\"nav.setFlashVar('cur_tab',3)\"></onenter>\n"
        "<onenter expr=\"garage.SetInputDelays()\"></onenter>\n"
        "<onenter expr=\"garage.MatchPickerToMiscColor()\"></onenter>\n"
        "<onexit expr=\"garage.ResetInputDelays()\"></onexit>\n"
        "<data name=\"fs_template\" expr=\"117\"></data>\n" +
        step("l1", "ChangeHue(2,-1)") + step("r1", "ChangeHue(2,1)") +
        "<transition event=\"uinput.lAnalogNotResting\" target=\"garage.ChangeSaturationBrightness(2)\"></transition>\n" +
        step("up", "ChangeBrightness(2,1)") + step("down", "ChangeBrightness(2,-1)") +
        step("right", "ChangeSaturation(2,1)") + step("left", "ChangeSaturation(2,-1)") +
        "</state>";
}

}  // namespace

// vehicle_sort.cpp's wrapper of game.setPrompt (sub_8220F040) calls these around the game's.
void TaillightPromptBegin(PPCContext& ctx) {
    g_row_prompt = ctx.r4.u32 == kPromptId;
    if (g_row_prompt) ctx.r4.u64 = kColorRowPrompt;
}

void TaillightPromptEnd() { g_row_prompt = false; }

// And its wrapper of the prompt widget's list: entries = {icon, key} pairs, r5 of them.
void TaillightPrompts(PPCContext& ctx, uint8_t* base) {
    const uint32_t entries = ctx.r4.u32;
    if (!g_row_prompt || !entries || ctx.r5.u32 != 2) return;
    const PPCContext saved = ctx;
    PauseMenuSetGameString("RxTailStock", "STOCK COLOR");
    const uint32_t key = Strings(base).stock;
    ctx = saved;
    if (!key) return;
    WriteGuestU32(base, entries + 16, kIconY);
    WriteGuestU32(base, entries + 20, key);
    ctx.r5.u64 = 3;
}

bool AmendPaintMenu(std::string& text) {
    constexpr const char* kLastOnEnter = "garage.MatchStateColorsToSavegame(PickColorB,6)\"></onenter>";
    constexpr const char* kLastRow = "<include src=\"elements/PaintColor.sc\" count=\"40\"></include>";
    constexpr const char* kClose = "</state>";
    const size_t enter = text.find(kLastOnEnter);
    const size_t second = text.find("id=\"PickColorB\"");
    if (enter == std::string::npos || second == std::string::npos) return false;
    const size_t include = text.find(kLastRow, second);
    if (include == std::string::npos) return false;
    size_t after = text.find(kClose, include);
    if (after == std::string::npos) return false;
    after += std::strlen(kClose);
    std::string states, rows, onenter;
    for (const Row& row : kRows) {
        // The row's name must be in the string table before the menu is built from this text.
        PauseMenuSetGameString(row.label_key, row.label);
        states += PickerState(row);
        rows += RowStates(row);
        onenter += "\n<onenter expr=\"garage.MatchStateColorsToSavegame(" + std::string(row.name) + "_Open," + std::to_string(row.color_id) + ")\"></onenter>\n"
                   "<onenter expr=\"garage.MatchMiscColor(" + std::to_string(row.color_id) + ")\"></onenter>";
    }
    const size_t picker = text.find("id=\"ColorPicker\"", after);
    if (picker == std::string::npos) return false;
    size_t picker_end = text.find(kClose, picker);
    if (picker_end == std::string::npos) return false;
    picker_end += std::strlen(kClose);
    // Back to front, so the earlier positions still hold.
    text.insert(picker_end, states);
    text.insert(after, rows);
    text.insert(enter + std::strlen(kLastOnEnter), onenter);
    return true;
}

extern "C" REX_FUNC(rex_sub_826A33E0) {
    if (const Row* row = RowOfColor(ctx.r4.u32)) {
        ShowOnRow(base, *row);
        return;
    }
    __imp__rex_sub_826A33E0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82699A58) {
    const uint32_t state = ctx.r4.u32;
    const uint32_t id = ctx.r5.u32;
    if (larecomp::decals::GarageCommand(id)) return;
    if (id >= 100) {
        uint32_t entity = 0;
        const uint32_t config = GarageCarConfig(base, &entity);
        if (CarbonMenuCommand(base, id, config, entity)) return;
    }
    for (const Row& row : kRows) {
        if (id != row.color_id && id != row.factory_id && id != row.cancel_id) continue;
        const uint32_t config = GarageCarConfig(base);
        if (!config) return;
        if (id == row.factory_id) {
            RestoreFactory(base, row, config);
            ShowOnRow(base, row);
        } else if (id == row.cancel_id) {
            if (g_picker_entry) Pick(base, row, config, g_picker_entry);
        } else {
            const uint32_t data = state ? CallGuest(kStateData, state, Strings(base).fs_color, 0u) : 0;
            if (data) Pick(base, row, config, ReadGuestU32(base, data + 4));
        }
        return;
    }
    __imp__rex_sub_82699A58(ctx, base);
}

extern "C" REX_FUNC(rex_sub_826A3280) {
    const Row* row = RowOfColor(ctx.r5.u32);
    if (!row) {
        __imp__rex_sub_826A3280(ctx, base);
        return;
    }
    const uint32_t garage = ctx.r3.u32;
    const uint32_t swatch = ctx.r4.u32;
    const uint32_t open = CallGuest(kFindState, Strings(base).open[row - kRows]);
    if (!open) return;
    WriteGuestU32(base, garage + kGarage_SlotState, swatch);
    WriteGuestU32(base, garage + kGarage_SlotIndex, CallGuest(ReadGuestU32(base, ReadGuestU32(base, open) + kState_ChildVfunc), open));
}

extern "C" REX_FUNC(rex_sub_826A0DA8) {
    const uint32_t garage = ctx.r3.u32;
    mcla::livery::ResetPickerSteps();
    const uint32_t config = GarageCarConfig(base);
    const Row* row = RowOfColor(ReadGuestU32(base, garage + kGarage_ColorId));
    if (!row || !config) {
        __imp__rex_sub_826A0DA8(ctx, base);
        return;
    }
    // The game's own picker setup knows the neon color, not this one: lend it the car's color for the call.
    g_picker_entry = Current(base, *row, config);
    uint32_t neon[3];
    for (int c = 0; c < 3; ++c) {
        neon[c] = ReadGuestU32(base, config + kCfg_NeonColor + 4 * c);
        WriteGuestF32(base, config + kCfg_NeonColor + 4 * c, float((g_picker_entry >> (16 - 8 * c)) & 0xFF) / 255.0f);
    }
    WriteGuestU32(base, garage + kGarage_ColorId, kNeonColorId);
    __imp__rex_sub_826A0DA8(ctx, base);
    WriteGuestU32(base, garage + kGarage_ColorId, row->color_id);
    for (int c = 0; c < 3; ++c) WriteGuestU32(base, config + kCfg_NeonColor + 4 * c, neon[c]);
}

extern "C" REX_FUNC(rex_sub_826A3BE8) {
    const uint32_t garage = ctx.r3.u32;
    mcla::livery::ResetPickerSteps();
    __imp__rex_sub_826A3BE8(ctx, base);
    FollowPicker(base, garage);
}

// MatchVehicleColor (paint, sub_826A1110) and MatchPickerToVinylColor (vinyl, sub_826A0B48):
// opening either picker starts with fresh saturation/brightness fractions.
extern "C" REX_FUNC(rex_sub_826A1110) {
    mcla::livery::ResetPickerSteps();
    __imp__rex_sub_826A1110(ctx, base);
}

extern "C" REX_FUNC(rex_sub_826A0B48) {
    mcla::livery::ResetPickerSteps();
    __imp__rex_sub_826A0B48(ctx, base);
}

extern "C" REX_FUNC(rex_sub_826A4088) {
    const uint32_t garage = ctx.r3.u32;
    bool continuous = false;
    const int delta = mcla::livery::ScalePickerStep(
        true, static_cast<uint32_t>(ctx.lr), garage, ctx.r4.u32, static_cast<int>(ctx.r5.s32),
        &continuous);
    if (continuous && delta == 0) return;
    if (continuous) ctx.r5.s64 = delta;
    __imp__rex_sub_826A4088(ctx, base);
    FollowPicker(base, garage);
}

extern "C" REX_FUNC(rex_sub_826A43D0) {
    const uint32_t garage = ctx.r3.u32;
    bool continuous = false;
    const int delta = mcla::livery::ScalePickerStep(
        false, static_cast<uint32_t>(ctx.lr), garage, ctx.r4.u32, static_cast<int>(ctx.r5.s32),
        &continuous);
    if (continuous && delta == 0) return;
    if (continuous) ctx.r5.s64 = delta;
    __imp__rex_sub_826A43D0(ctx, base);
    FollowPicker(base, garage);
}
#else
#include <rex/ppc/context.h>
#include <string>
void TaillightPromptBegin(PPCContext&) {}
void TaillightPromptEnd() {}
void TaillightPrompts(PPCContext&, uint8_t*) {}
bool AmendPaintMenu(std::string&) { return false; }
#endif  // REXGLUE_HAS_XEO3_TARGET

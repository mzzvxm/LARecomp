// Player-made decals inside the game.
//
// Shapes. The shape catalog (*kShapeDb, built by sub_8239A5D8 from vinyl_shapes.list)
// holds 23 groups of names, and the shape library (*kShapeLib, sub_8236E400) one
// streaming descriptor per name. Group 9 ("stock") has 21 shapes no menu shows; it is
// grown to 1000 (decal_format.h says which index is what). Every index we add streams one
// of the game's own 512 x 512 shapes, and the pixels are replaced as the game places the
// loaded resource (sub_82370BE0), before anything draws it. The editor's icons work the
// same way on the UI's streamed textures (sub_82213398 registers, sub_82213AA8 places).
//
// So a picture may change at any time: a loaded shape is rewritten where it is, and the
// cars that wear it are asked to build their vinyl texture again (model + 608, the
// game's own request).
//
// The tab. AmendShapesMenu adds a 23rd one to the shapes menu. The game would show group
// 23 for it (its flat list of every name), so while it fills the icons (sub_8269CF68) that
// entry points at our list, and the shape it sets (sub_82699E68) is put right after.

#ifndef REXGLUE_HAS_XEO3_TARGET

#include "decals.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <rex/platform/file.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "decal_image.h"
#include "decal_library.h"
#include "decals_window.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/menus/menu_items.h"
#include "mc_engine/online/rate_my_ride/rmr_client.h"
#include "settings/immortal.h"

REX_EXTERN(__imp__rex_sub_8239A5D8);  // shape catalog: read vinyl_shapes.list
REX_EXTERN(__imp__rex_sub_82399E08);  // shape catalog: read vinyl_aspect_ratios.list
REX_EXTERN(__imp__rex_sub_8236E400);  // shape library: one descriptor per name
REX_EXTERN(__imp__rex_sub_82370BE0);  // shape library: a loaded shape is placed
REX_EXTERN(__imp__rex_sub_82213398);  // UI textures: read streamables[_n].xlist
REX_EXTERN(__imp__rex_sub_82213AA8);  // UI textures: a loaded one is placed
REX_EXTERN(__imp__rex_sub_8269CF68);  // garage.RefreshVinylIcons
REX_EXTERN(__imp__rex_sub_82699E68);  // garage.ChangeVinylShape
REX_EXTERN(__imp__rex_sub_82130528);  // operator new
REX_EXTERN(__imp__rex_sub_821D2A58);  // string = text
REX_EXTERN(__imp__rex_sub_821E2748);  // streaming descriptor constructor
REX_EXTERN(__imp__rex_sub_823C95B0);  // UI textures: find by name
REX_EXTERN(__imp__rex_sub_823CA788);  // UI textures: insert
REX_EXTERN(__imp__rex_sub_822A3998);  // (players, index) -> player
REX_EXTERN(__imp__rex_sub_82393118);  // (block, surface, slot) -> layer
REX_EXTERN(__imp__rex_sub_8268DA78);  // state: (name, create) data value {type, value}

namespace larecomp::decals {
namespace {

using larecomp::guest::Call;

constexpr uint32_t kShapeDb = 0x828CD0F8;
constexpr uint32_t kShapeLib = 0x8288DFC4;
constexpr uint32_t kPlayers = 0x82874374;
constexpr uint32_t kShapeIdName = 0x820B908C;  // "ShapeID"

constexpr uint32_t kDbGroups = 96;    // +8*group: names*, u16 count, u16 capacity
constexpr uint32_t kDbAspects = 288;  // +8*group: u8 flags*, u16 count, u16 capacity
constexpr uint32_t kLibCounts = 12;
constexpr uint32_t kLibDescriptors = 4 * 26;
constexpr uint32_t kLibRefs = 4 * 49;
constexpr uint32_t kLibStamps = 4 * 72;
constexpr uint32_t kDescriptorBytes = 16;
constexpr uint32_t kLoaded = 0x30000000;

constexpr uint32_t kLayers = 2244;  // in the block
constexpr uint32_t kLayerSlots = 288;

constexpr uint32_t kSliderParent = 32;
constexpr uint32_t kSliderCount = 56;
constexpr uint32_t kGetPosition = 336;  // vtable
constexpr uint32_t kNamesRoom = kLibraryCount + 64;
// The icon strip asks for 26 rows around the cursor and wraps once.
constexpr uint32_t kStripRows = 32;

constexpr const char* kTemplate = "vnyl_animal_00";
constexpr const char* kTabKey = "LAR_CustomDecals";

inline uint16_t Read16(const uint8_t* base, uint32_t ea) {
    return uint16_t((uint32_t(base[ea]) << 8) | base[ea + 1]);
}
inline void Write16(uint8_t* base, uint32_t ea, uint16_t v) {
    base[ea] = uint8_t(v >> 8);
    base[ea + 1] = uint8_t(v);
}
inline bool IsPtr(uint32_t ea) { return ea >= 0x10000u && ea < 0xFFFF0000u; }

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Changes {
    std::mutex mutex;
    std::vector<uint32_t> indices;
};
Changes& TheChanges() {
    static Changes& c = larecomp::Leak<Changes>();
    return c;
}
void PictureChanged(uint32_t index) {
    Changes& c = TheChanges();
    std::lock_guard<std::mutex> lock(c.mutex);
    c.indices.push_back(index);
}

std::filesystem::path DataDir() { return rmr::client::UserDataRoot() / "decals"; }

Library& TheLibrary() {
    static Library& library = [&]() -> Library& {
        Library& l = larecomp::Leak<Library>(
            rex::platform::GetExecutableFolder() / "decals", DataDir(),
            [](bool warning, const std::string& text) {
                if (warning)
                    LARECOMP_APP_WARN("[decals] {}", text);
                else
                    LARECOMP_APP_INFO("[decals] {}", text);
            });
        l.Load();
        return l;
    }();
    return library;
}

// Where the game is told to look for pictures; the folder is made so it can be found.
void Watch() {
    std::error_code ec;
    std::filesystem::create_directories(TheLibrary().pictures(), ec);
    for (;;) {
        MyDecalsChanged();
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}

const SharedBytes& Placeholder() {
    static const SharedBytes& tex = larecomp::Leak<SharedBytes>([] {
        Bytes out;
        BuildTex(PlaceholderPicture(), out);
        return std::make_shared<const Bytes>(std::move(out));
    }());
    return tex;
}

// Null: nothing to show, the shape stays clear.
SharedBytes TexOf(uint32_t index) {
    if (index == kPlaceholder) return Placeholder();
    Decal d;
    if (!IsLibraryIndex(index) || !TheLibrary().ByIndex(index, d)) return nullptr;
    return TheLibrary().store().Tex(d.hash);
}

// ------------------------------------------------------------ pixels

bool g_shapes_ready = false;  // the group was grown and the descriptors made
bool g_icons_ready = false;
uint32_t g_names = 0;       // guest: char*[kGroupSize], the grown group
uint32_t g_first_ours = 0;  // group indices below are the game's (or a mod's)
std::unordered_map<uint32_t, uint32_t>& g_icon_entries =
    larecomp::Leak<std::unordered_map<uint32_t, uint32_t>>();  // entry -> index
std::unordered_map<uint32_t, uint32_t>& g_icon_of =
    larecomp::Leak<std::unordered_map<uint32_t, uint32_t>>();  // index -> entry

uint8_t* TexelMemory(uint32_t address) {
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !address) return nullptr;
    // Through the window the game itself wrote them, so the renderer sees the write.
    return address >= 0xA0000000u ? memory->TranslateVirtual<uint8_t*>(address)
                                  : memory->TranslatePhysical<uint8_t*>(address & 0x1FFFFFFFu);
}

// `wrapper` is the engine's texture. Its fetch constant must be the one of the texture
// our bytes are laid out for; anything else (a mod's template) is left alone.
bool WriteTexels(uint8_t* base, uint32_t wrapper, bool icon, const SharedBytes& tex) {
    const uint32_t d3d = IsPtr(wrapper) ? ReadGuestU32(base, wrapper + 0x1C) : 0;
    if (!IsPtr(d3d)) return false;
    uint32_t fetch[6];
    for (uint32_t i = 0; i < 6; ++i) fetch[i] = ReadGuestU32(base, d3d + 0x1C + 4 * i);
    const uint32_t pitch = (fetch[0] >> 22) & 0x1FF;
    const bool dxt5_8in16 = (fetch[1] & 0xFF) == 0x54;
    const bool expected = (fetch[0] >> 31) && dxt5_8in16 && pitch == (icon ? 4u : 16u) &&
                          (fetch[2] & 0x3FFFFFF) == (icon ? 0x7E03Fu : 0x3FE1FFu);
    if (!expected) {
        static bool said = false;
        if (!std::exchange(said, true))
            LARECOMP_APP_ERROR("[decals] {} is not the texture the game shipped ({:08X} {:08X} {:08X}): "
                               "custom decals cannot be shown",
                               kTemplate, fetch[0], fetch[1], fetch[2]);
        return false;
    }
    uint8_t* top = TexelMemory(fetch[1] & 0xFFFFF000u);
    if (!top) return false;
    const auto put = [&](uint8_t* to, size_t from, size_t bytes) {
        if (tex)
            std::memcpy(to, tex->data() + from, bytes);
        else
            std::memset(to, 0, bytes);
    };
    if (icon) {
        put(top, kShapeBytes, kIconBytes);
        return true;
    }
    constexpr size_t kTop = kPictureBytes;
    put(top, 0, kTop);
    if (uint8_t* mips = TexelMemory(fetch[5] & 0xFFFFF000u)) put(mips, kTop, kShapeBytes - kTop);
    return true;
}

uint32_t DescriptorOf(const uint8_t* base, uint32_t index) {
    const uint32_t lib = ReadGuestU32(base, kShapeLib);
    const uint32_t table = IsPtr(lib) ? ReadGuestU32(base, lib + kLibDescriptors + 4 * kGroup) : 0;
    return IsPtr(table) ? table + kDescriptorBytes * index : 0;
}

void WriteShape(uint8_t* base, uint32_t descriptor, uint32_t index) {
    const uint32_t shape = ReadGuestU32(base, descriptor);
    if (IsPtr(shape)) WriteTexels(base, ReadGuestU32(base, shape + 8), false, TexOf(index));
}

void WriteIcon(uint8_t* base, uint32_t entry, uint32_t index) {
    const uint32_t object = ReadGuestU32(base, entry);
    const uint32_t list = IsPtr(object) ? ReadGuestU32(base, object + 24) : 0;
    if (IsPtr(list)) WriteTexels(base, ReadGuestU32(base, list), true, TexOf(index));
}

// ------------------------------------------------------------ cars

// When each index last got another picture, so a car knows whether its vinyl texture
// is older. Game thread only.
// g_models_mutex: cars are drawn from more than one thread.
std::mutex g_models_mutex;
uint32_t g_serial = 0;
std::unordered_map<uint32_t, uint32_t>& g_changed_at =
    larecomp::Leak<std::unordered_map<uint32_t, uint32_t>>();
struct Seen {
    uint32_t serial = 0;
    int64_t next_ms = 0;
};
std::unordered_map<uint32_t, Seen>& g_models = larecomp::Leak<std::unordered_map<uint32_t, Seen>>();

}  // namespace

void ModelSeen(uint8_t* base, uint32_t model) {
    if (!g_shapes_ready) return;
    const int64_t now = NowMs();
    std::lock_guard<std::mutex> lock(g_models_mutex);
    Seen& seen = g_models[model];
    if (now < seen.next_ms) return;
    seen.next_ms = now + 1000;
    const uint32_t paint = ReadGuestU32(base, model + 20);
    const uint32_t config = IsPtr(paint) ? ReadGuestU32(base, paint + 132) : 0;
    if (!IsPtr(config)) return;
    uint32_t newest = 0;
    for (uint32_t slot = 0; slot < kLayerSlots; ++slot) {
        const uint32_t layer = config + 64 + kLayers + uint32_t(kLayerBytes) * slot;
        const uint32_t shape = Read16(base, layer + 16);
        if (!IsOurShape(shape) || base[layer + 19]) continue;
        const uint32_t index = shape - kShapeBase;
        if (const auto it = g_changed_at.find(index); it != g_changed_at.end())
            newest = std::max(newest, it->second);
    }
    if (newest <= seen.serial) return;
    // One build at a time (+604..+607 are its stages, sub_8235AC78). +606 is the vinyl
    // editor's: it draws the surface again every frame, new pictures included, and a full
    // build asked for under it takes the car away from it (sub_8236FCE8 reads 0x84). The
    // surfaces it does not have open follow when it lets go.
    if (ReadGuestU32(base, model + 604) || base[model + 608] || base[model + 6486]) return;
    seen.serial = newest;
    base[model + 608] = 1;
}

void Tick(uint8_t* base) {
    if (!g_shapes_ready) return;
    static bool started = false;
    if (!std::exchange(started, true)) std::thread(Watch).detach();
    std::vector<uint32_t> changed;
    {
        Changes& c = TheChanges();
        std::lock_guard<std::mutex> lock(c.mutex);
        changed.swap(c.indices);
    }
    if (!changed.empty()) {
        std::sort(changed.begin(), changed.end());
        changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
        for (const uint32_t index : changed) {
            const uint32_t descriptor = DescriptorOf(base, index);
            if (descriptor && (ReadGuestU32(base, descriptor + 8) & kLoaded) == kLoaded)
                WriteShape(base, descriptor, index);
            if (const auto it = g_icon_of.find(index);
                it != g_icon_of.end() && (ReadGuestU32(base, it->second + 8) & kLoaded) == kLoaded)
                WriteIcon(base, it->second, index);
        }
        // After the pixels: a car that builds its texture again must find the new ones.
        std::lock_guard<std::mutex> lock(g_models_mutex);
        ++g_serial;
        for (const uint32_t index : changed) g_changed_at[index] = g_serial;
    }
    // A language switch builds the string table again.
    static uint32_t frame = 0;
    if (frame++ % 60 == 0) {
        mcla_menu::SetGameText(kTabKey, "CUSTOM");
    }
    static int64_t sweep = 0;
    if (const int64_t now = NowMs(); now > sweep) {
        sweep = now + 60000;
        std::lock_guard<std::mutex> lock(g_models_mutex);
        std::erase_if(g_models, [&](const auto& m) { return m.second.next_ms + 60000 < now; });
    }
}

// ------------------------------------------------------------ the tab

bool AmendShapesMenu(std::string& text) {
    if (text.find(kTabKey) != std::string::npos) return false;
    const size_t menu = text.find("<state id=\"Vinyl_Shapes\"");
    if (menu == std::string::npos) return false;
    // The tabs end where the game's last one does: whatever a mod added after it stays.
    const std::string count = "nav.setFlashVar('tabs_count',22)";
    const size_t tabs = text.find(count, menu);
    const size_t last = text.find("'VE_fontSDBlack'", menu);
    const size_t end = last == std::string::npos ? last : text.find("</include>", last);
    const size_t close = text.find("</state>", menu);
    if (tabs == std::string::npos || end == std::string::npos || close == std::string::npos ||
        tabs > close || end > close)
        return false;
    const std::string key = std::string("'") + kTabKey + "'";
    const std::string tab =
        "\r\n      <onenter expr=\"nav.setFlashArray('tabs',22," + key + ")\"></onenter>"
        "\r\n      <onenter expr=\"nav.setFlashArray('tabs_iconID',22,207)\"></onenter>"
        "\r\n      <state class=\"UISlider\">"
        "\r\n        <data name=\"fs_description\" expr=\"" + key + "\"></data>"
        "\r\n        <data name=\"fs_template\" expr=\"102\"></data>"
        "\r\n        <data name=\"fs_List_max\" expr=\"7\"></data>"
        "\r\n        <data name=\"SliderMax\" expr=\"1\"></data>"
        "\r\n        <data name=\"SliderHorizontal\" expr=\"true\"></data>"
        "\r\n        <data name=\"ShapeID\" expr=\"" + std::to_string(kGroup) + "\"></data>"
        "\r\n        <onenter expr=\"nav.setFlashVar('cur_tab',23)\"></onenter>"
        "\r\n        <onenter expr=\"garage.RefreshVinylIcons()\"></onenter>"
        "\r\n        <onenter expr=\"garage.ChangeVinylShape()\"></onenter>"
        "\r\n        <transition event=\"UI.ListSelectionChanged\" consume=\"false\">"
        "\r\n          <action expr=\"game.playSound('UI_MENU_NAV_UP')\"></action>"
        "\r\n          <action expr=\"garage.RefreshVinylIcons()\"></action>"
        "\r\n          <action expr=\"garage.ChangeVinylShape()\"></action>"
        "\r\n        </transition>"
        "\r\n      </state>";
    text.insert(end + std::strlen("</include>"), tab);
    text.replace(tabs, count.size(), "nav.setFlashVar('tabs_count',23)");
    return true;
}

namespace {

// The rows of the tab, as group indices.
std::vector<uint32_t> Rows() {
    std::vector<uint32_t> rows;
    for (const Decal& d : TheLibrary().Listed()) rows.push_back(d.index);
    if (rows.empty()) rows.push_back(kPlaceholder);
    return rows;
}

bool IsOurTab(uint32_t state) {
    const uint32_t value = Call<uint32_t>(__imp__rex_sub_8268DA78, state, kShapeIdName, 0);
    const uint8_t* base = larecomp::guest::Membase();
    return g_shapes_ready && IsPtr(value) && ReadGuestU32(base, value + 4) == kGroup;
}

uint32_t PositionOf(const uint8_t* base, uint32_t state) {
    PPCFunc* fn = nullptr;
    if (auto* rt = REX_RUNTIME())
        fn = rt->FindFunction(ReadGuestU32(base, ReadGuestU32(base, state) + kGetPosition)).value_or(nullptr);
    return fn ? Call<uint32_t>(fn, state) : 0;
}

// The layer the vinyl editor is on, as sub_82699E68 finds it.
uint32_t CurrentEditorLayer(const uint8_t* base, uint32_t garage) {
    const uint32_t player = Call<uint32_t>(__imp__rex_sub_822A3998, ReadGuestU32(base, kPlayers), 0);
    const uint32_t vehicle = IsPtr(player) ? ReadGuestU32(base, player + 48) : 0;
    const uint32_t config = IsPtr(vehicle) ? ReadGuestU32(base, vehicle + 132) : 0;
    if (!IsPtr(config)) return 0;
    return Call<uint32_t>(__imp__rex_sub_82393118, config + 64, ReadGuestU32(base, garage + 57696),
                          ReadGuestU32(base, garage + 57692));
}

// Grows group 9 to kGroupSize names. The strings are the game's own kind, so the
// catalog can free them.
void GrowGroup(uint8_t* base, uint32_t db) {
    const uint32_t group = db + kDbGroups + 8 * kGroup;
    const uint32_t old = ReadGuestU32(base, group);
    const uint32_t count = Read16(base, group + 4);
    if (!IsPtr(old) || count == 0 || count > kBlankIndex) {
        LARECOMP_APP_ERROR("[decals] shape group {} has {} names: no custom decals", kGroup, count);
        return;
    }
    const uint32_t names = Call<uint32_t>(__imp__rex_sub_82130528, 4 * kGroupSize);
    auto* memory = larecomp::guest::AddressSpace();
    const uint32_t text = memory ? memory->SystemHeapAlloc(32, 16) : 0;
    if (!IsPtr(names) || !text) return;
    std::memcpy(base + names, base + old, 4 * count);
    std::memset(base + names + 4 * count, 0, 4 * (kGroupSize - count));
    for (uint32_t i = count; i < kGroupSize; ++i) {
        std::snprintf(reinterpret_cast<char*>(base + text), 32, "vnyl_custom_%03u", i);
        Call<void>(__imp__rex_sub_821D2A58, names + 4 * i, text);
    }
    WriteGuestU32(base, group, names);
    Write16(base, group + 4, uint16_t(kGroupSize));
    Write16(base, group + 6, uint16_t(kGroupSize));
    g_names = names;
    g_first_ours = count;
}

// The library's tables of the grown group, made as sub_8236E400 makes them, every index
// of ours reading the template's file.
void MakeDescriptors(uint8_t* base, uint32_t lib) {
    const uint32_t old = ReadGuestU32(base, lib + kLibDescriptors + 4 * kGroup);
    const uint32_t games = ReadGuestU32(base, lib + kLibDescriptors);  // group 0, index 0
    const uint32_t handle = IsPtr(games) ? ReadGuestU32(base, games + 4) : 0xFFFFFFFFu;
    const uint32_t block = Call<uint32_t>(__imp__rex_sub_82130528, kDescriptorBytes * kGroupSize + 16);
    const uint32_t refs = Call<uint32_t>(__imp__rex_sub_82130528, 4 * kGroupSize);
    const uint32_t stamps = Call<uint32_t>(__imp__rex_sub_82130528, 4 * kGroupSize);
    if (handle == 0xFFFFFFFFu || !IsPtr(old) || !IsPtr(block) || !IsPtr(refs) || !IsPtr(stamps)) {
        LARECOMP_APP_ERROR("[decals] no {}: no custom decals", kTemplate);
        return;
    }
    const uint32_t table = block + 16;
    WriteGuestU32(base, table - 4, kGroupSize);
    std::memset(base + refs, 0, 4 * kGroupSize);
    std::memset(base + stamps, 0, 4 * kGroupSize);
    std::memcpy(base + table, base + old, kDescriptorBytes * g_first_ours);
    for (uint32_t i = g_first_ours; i < kGroupSize; ++i) {
        const uint32_t d = table + kDescriptorBytes * i;
        Call<void>(__imp__rex_sub_821E2748, d);
        WriteGuestU32(base, d, 0);
        WriteGuestU32(base, d + 4, handle);
        WriteGuestU32(base, d + 8, ReadGuestU32(base, games + 8) & ~kLoaded);
        WriteGuestU32(base, d + 12, 0);
    }
    WriteGuestU32(base, lib + kLibCounts + 4 * kGroup, kGroupSize);
    WriteGuestU32(base, lib + kLibDescriptors + 4 * kGroup, table);
    WriteGuestU32(base, lib + kLibRefs + 4 * kGroup, refs);
    WriteGuestU32(base, lib + kLibStamps + 4 * kGroup, stamps);
    g_shapes_ready = true;
    LARECOMP_APP_INFO("[decals] {} in the library, folder {}", TheLibrary().Listed().size(),
                      TheLibrary().pictures().string());
}

// One streamed UI texture per name of ours the editor can show.
void MakeIcons(uint8_t* base, uint32_t manager) {
    auto* memory = larecomp::guest::AddressSpace();
    const uint32_t text = memory ? memory->SystemHeapAlloc(64, 16) : 0;
    if (!text) return;
    const uint32_t name = text + 16;  // [text] = char*, [text+4] = entry
    WriteGuestU32(base, text, name);
    std::snprintf(reinterpret_cast<char*>(base + name), 40, "%s", kTemplate);
    const uint32_t found = Call<uint32_t>(__imp__rex_sub_823C95B0, manager, text);
    const uint32_t games = IsPtr(found) ? ReadGuestU32(base, found) : 0;
    if (!IsPtr(games)) {
        LARECOMP_APP_ERROR("[decals] no icon {}: the CUSTOM tab has no icons", kTemplate);
        return;
    }
    const auto add = [&](uint32_t index) {
        const uint32_t entry = Call<uint32_t>(__imp__rex_sub_82130528, 20);
        if (!IsPtr(entry)) return;
        Call<void>(__imp__rex_sub_821E2748, entry);
        WriteGuestU32(base, entry, 0);
        WriteGuestU32(base, entry + 4, ReadGuestU32(base, games + 4));
        WriteGuestU32(base, entry + 8, ReadGuestU32(base, games + 8) & ~kLoaded);
        WriteGuestU32(base, entry + 12, 0);
        WriteGuestU32(base, entry + 16, 0);
        std::snprintf(reinterpret_cast<char*>(base + name), 40, "vnyl_custom_%03u", index);
        WriteGuestU32(base, text, name);
        WriteGuestU32(base, text + 4, entry);
        Call<void>(__imp__rex_sub_823CA788, manager, text, text + 4);
        g_icon_entries[entry] = index;
        g_icon_of[index] = entry;
    };
    add(kPlaceholder);
    for (uint32_t i = 0; i < kLibraryCount; ++i) add(kLibraryFirst + i);
    g_icons_ready = true;
}

}  // namespace

// ------------------------------------------------------------ the window

Library& MyDecals() { return TheLibrary(); }

void MyDecalsChanged() {
    std::vector<uint32_t> changed;
    TheLibrary().Scan(&changed);
    for (const uint32_t index : changed) PictureChanged(index);
}

}  // namespace larecomp::decals

// ------------------------------------------------------------ hooks

using namespace larecomp::decals;

extern "C" REX_FUNC(rex_sub_8239A5D8) {
    const uint32_t db = ctx.r3.u32;
    __imp__rex_sub_8239A5D8(ctx, base);
    GrowGroup(base, db);
}

extern "C" REX_FUNC(rex_sub_82399E08) {
    const uint32_t db = ctx.r3.u32;
    __imp__rex_sub_82399E08(ctx, base);
    if (!g_names) return;
    // Square pictures, like the template.
    const uint32_t games = ReadGuestU32(base, db + kDbAspects);
    const uint32_t flags = ReadGuestU32(base, db + kDbAspects + 8 * kGroup);
    if (!IsPtr(games) || !IsPtr(flags)) return;
    std::memset(base + flags + g_first_ours, base[games], kGroupSize - g_first_ours);
    Write16(base, db + kDbAspects + 8 * kGroup + 4, uint16_t(kGroupSize));
}

extern "C" REX_FUNC(rex_sub_8236E400) {
    const uint32_t lib = ctx.r3.u32;
    const uint32_t db = ReadGuestU32(base, kShapeDb);
    const uint32_t count = db + kDbGroups + 8 * kGroup + 4;
    // It opens a file per name: only for those that have one.
    if (g_names) Write16(base, count, uint16_t(g_first_ours));
    __imp__rex_sub_8236E400(ctx, base);
    if (!g_names) return;
    Write16(base, count, uint16_t(kGroupSize));
    MakeDescriptors(base, lib);
}

extern "C" REX_FUNC(rex_sub_82370BE0) {
    const uint32_t descriptor = ctx.r3.u32;
    __imp__rex_sub_82370BE0(ctx, base);
    if (!g_shapes_ready) return;
    const uint32_t first = DescriptorOf(base, 0);
    if (descriptor < first + kDescriptorBytes * g_first_ours ||
        descriptor >= first + kDescriptorBytes * kGroupSize)
        return;
    WriteShape(base, descriptor, (descriptor - first) / kDescriptorBytes);
}

extern "C" REX_FUNC(rex_sub_82213398) {
    const uint32_t manager = ctx.r3.u32;
    const bool first = ctx.r4.u32 == 0;
    __imp__rex_sub_82213398(ctx, base);
    if (first && !g_icons_ready) MakeIcons(base, manager);
}

extern "C" REX_FUNC(rex_sub_82213AA8) {
    const uint32_t entry = ctx.r3.u32;
    __imp__rex_sub_82213AA8(ctx, base);
    const auto it = g_icon_entries.find(entry);
    if (it != g_icon_entries.end() && (ReadGuestU32(base, entry + 8) & kLoaded) == kLoaded)
        WriteIcon(base, entry, it->second);
}

extern "C" REX_FUNC(rex_sub_8269CF68) {
    const uint32_t state = ctx.r4.u32;
    if (!IsOurTab(state)) {
        __imp__rex_sub_8269CF68(ctx, base);
        return;
    }
    static uint32_t list = 0;
    if (!list)
        if (auto* memory = larecomp::guest::AddressSpace()) list = memory->SystemHeapAlloc(4 * kNamesRoom, 16);
    const uint32_t tab = PositionOf(base, ReadGuestU32(base, state + kSliderParent));
    const uint32_t group =
        ReadGuestU32(base, kShapeDb) + kDbGroups + 8 * (tab > 8 ? tab + 1 : tab);
    if (!list || tab > 22) return;
    const std::vector<uint32_t> rows = Rows();
    WriteGuestU32(base, state + kSliderCount, uint32_t(rows.size()));
    // A short list repeats, so every icon of the strip has a name.
    uint32_t shown = uint32_t(rows.size());
    while (shown < kStripRows) shown += uint32_t(rows.size());
    for (uint32_t i = 0; i < shown; ++i)
        WriteGuestU32(base, list + 4 * i, ReadGuestU32(base, g_names + 4 * rows[i % rows.size()]));
    const uint32_t names = ReadGuestU32(base, group), count = ReadGuestU32(base, group + 4);
    WriteGuestU32(base, group, list);
    Write16(base, group + 4, uint16_t(shown));
    __imp__rex_sub_8269CF68(ctx, base);
    WriteGuestU32(base, group, names);
    WriteGuestU32(base, group + 4, count);
}

extern "C" REX_FUNC(rex_sub_82699E68) {
    const uint32_t state = ctx.r4.u32;
    if (!IsOurTab(state)) {
        __imp__rex_sub_82699E68(ctx, base);
        return;
    }
    const std::vector<uint32_t> rows = Rows();
    // An empty folder: the layer keeps the shape it has.
    if (rows.front() == kPlaceholder) {
        ctx.r3.u64 = 0;
        return;
    }
    const uint32_t position = PositionOf(base, state);
    const uint32_t row = std::min<uint32_t>(position, uint32_t(rows.size()) - 1);
    const uint32_t garage = ctx.r3.u32;
    __imp__rex_sub_82699E68(ctx, base);
    const uint64_t result = ctx.r3.u64;
    const uint32_t layer = CurrentEditorLayer(base, garage);
    if (IsPtr(layer)) Write16(base, layer + 16, uint16_t(kShapeBase + rows[row]));
    ctx.r3.u64 = result;
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include "decals.h"
namespace larecomp::decals {
bool AmendShapesMenu(std::string&) { return false; }
void Tick(uint8_t*) {}
void ModelSeen(uint8_t*, uint32_t) {}
}  // namespace larecomp::decals
#endif  // REXGLUE_HAS_XEO3_TARGET

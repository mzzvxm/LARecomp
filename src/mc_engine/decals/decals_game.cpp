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
//
// Online. A car leaves with wire numbers in place of ours (sub_82393E20 writes one layer),
// and wire numbers of a car that arrives become indices of the online range.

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
#include "decal_online.h"
#include "decals_ui.h"
#include "decals_window.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/menus/menu_items.h"
#include "mc_engine/online/friends/friends.h"
#include "mc_engine/online/online_enabled.h"
#include "mc_engine/online/identity/identity_store.h"
#include "mc_engine/online/rate_my_ride/rmr_client.h"
#include "mc_engine/online/rate_my_ride/rmr_net.h"
#include "settings/immortal.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_8239A5D8);  // shape catalog: read vinyl_shapes.list
REX_EXTERN(__imp__rex_sub_82399E08);  // shape catalog: read vinyl_aspect_ratios.list
REX_EXTERN(__imp__rex_sub_8236E400);  // shape library: one descriptor per name
REX_EXTERN(__imp__rex_sub_82370BE0);  // shape library: a loaded shape is placed
REX_EXTERN(__imp__rex_sub_82213398);  // UI textures: read streamables[_n].xlist
REX_EXTERN(__imp__rex_sub_82213AA8);  // UI textures: a loaded one is placed
REX_EXTERN(__imp__rex_sub_8269CF68);  // garage.RefreshVinylIcons
REX_EXTERN(__imp__rex_sub_82699E68);  // garage.ChangeVinylShape
REX_EXTERN(__imp__rex_sub_82393E20);  // CarConfig export: one vinyl layer
REX_EXTERN(__imp__rex_sub_82130528);  // operator new
REX_EXTERN(__imp__rex_sub_821D2A58);  // string = text
REX_EXTERN(__imp__rex_sub_821E2748);  // streaming descriptor constructor
REX_EXTERN(__imp__rex_sub_823C95B0);  // UI textures: find by name
REX_EXTERN(__imp__rex_sub_823CA788);  // UI textures: insert
REX_EXTERN(__imp__rex_sub_822A3998);  // (players, index) -> player
REX_EXTERN(__imp__rex_sub_821E80F8);  // (players, index): there is one
REX_EXTERN(__imp__rex_sub_822051A0);  // (gamer, 0) -> player index
REX_EXTERN(__imp__rex_sub_82388580);  // (0) -> the local player's seat, +4 = profile
REX_EXTERN(__imp__rex_sub_82393118);  // (block, surface, slot) -> layer
REX_EXTERN(__imp__rex_sub_8268DA78);  // state: (name, create) data value {type, value}

namespace larecomp::decals {
namespace {

using larecomp::guest::Call;

constexpr uint32_t kShapeDb = 0x828CD0F8;
constexpr uint32_t kShapeLib = 0x8288DFC4;
constexpr uint32_t kSurfaceCaps = 0x820510B0;
constexpr uint32_t kSurfaceStarts = 0x827E9770;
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
constexpr const char* kRowKey = "LAR_EditorDecals";
constexpr uint32_t kRowCommand = 130;  // garage.SetMiscColor: past the game's ids and the paint shop's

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

// One request to the server the rides go to. Worker thread: it may wait.
std::optional<net::Reply> Send(const net::Request& in) {
    static std::string without;  // a server that has no decals, and when it said so
    static int64_t said_ms = 0;
    const rmr::client::Target to = rmr::client::CurrentDestination().Wait();
    if (!to.remote || !larecomp::OnlineEnabled()) return std::nullopt;
    const std::string key = to.host + ":" + std::to_string(to.port);
    if (key == without && NowMs() < said_ms + 10 * 60 * 1000) return std::nullopt;
    net::Request q = in;
    q.token = rmr::client::PlayerToken();
    q.name = larecomp::identity::Nick();
    const rmr::net::PostResult r =
        rmr::net::Post(to.host, to.port, net::kHttpPath, net::Encode(q),
                       rmr::net::kConnectTimeoutMs, rmr::net::kIoTimeoutMs);
    if (r.transport_ok && r.status == 404) {
        if (key != without)
            LARECOMP_APP_WARN("[decals] server {} has no decals yet: they are not sent or received", key);
        without = key;
        said_ms = NowMs();
        return std::nullopt;
    }
    net::Reply a;
    if (!r.transport_ok || r.status != 200 || !net::Decode(q.op, r.body, a)) return std::nullopt;
    without.clear();
    return a;
}

Online& TheOnline() {
    static Online& online = larecomp::Leak<Online>(
        DataDir() / "cache", TheLibrary().store(), Send, PictureChanged,
        [](bool warning, const std::string& text) {
            if (warning)
                LARECOMP_APP_WARN("[decals] {}", text);
            else
                LARECOMP_APP_INFO("[decals] {}", text);
        });
    return online;
}

Online::Options CurrentOptions() {
    namespace s = larecomp::settings;
    Online::Options o;
    if (larecomp::OnlineEnabled()) {
        const rmr::client::Destination to = rmr::client::CurrentDestination();
        if (to.own.remote) o.server = to.own.host + ":" + std::to_string(to.own.port);
    }
    const std::string show = s::decals_show.Get();
    o.show = show == "nobody"    ? Online::Show::kNobody
             : show == "friends" ? Online::Show::kFriends
                                 : Online::Show::kEveryone;
    o.keep = s::decals_keep.Get();
    o.max_bytes = uint64_t(s::decals_cache_mb.Get()) << 20;
    o.allow_saving = s::decals_allow_saving.Get();
    return o;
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
    if (IsOnlineIndex(index)) return TheOnline().Tex(index);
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

// ------------------------------------------------------------ the players around

constexpr uint32_t kNetwork = 0x8286D800;
constexpr uint32_t kGamers = 31;

struct RoomPlayer {
    uint64_t number = 0;
    std::string name;
    std::vector<uint32_t> decals;  // online indices on the car
};
std::vector<RoomPlayer>& g_room = larecomp::Leak<std::vector<RoomPlayer>>();
uint64_t g_picked = 0;             // the player the DECALS page is on
std::string& g_done = larecomp::Leak<std::string>();  // what its last button did
// REPORT asks once more before anything is sent.
struct ReportRow {
    uint64_t player = 0;
    bool sent = false;
};
ReportRow g_report;

// The game's own list of who is in the session: session + 12, 31 gamers; a gamer's
// number is at +80 (sub_822734B0 opens the gamer card with it), the name at +92.
void WalkRoom(const uint8_t* base) {
    std::vector<RoomPlayer> room;
    const uint32_t network = ReadGuestU32(base, kNetwork), players = ReadGuestU32(base, kPlayers);
    const uint32_t seat = IsPtr(network) ? Call<uint32_t>(__imp__rex_sub_82388580, 0) : 0;
    const uint32_t profiles = IsPtr(seat) ? ReadGuestU32(base, network + 4284) : 0;
    const uint32_t session =
        IsPtr(profiles) ? ReadGuestU32(base, profiles + 10832 * ReadGuestU32(base, seat + 4) + 208) : 0;
    for (uint32_t i = 0; IsPtr(session) && IsPtr(players) && i < kGamers; ++i) {
        const uint32_t gamer = ReadGuestU32(base, session + 12 + 4 * i);
        if (!IsPtr(gamer) || !base[gamer + 279]) continue;
        const uint32_t index = Call<uint32_t>(__imp__rex_sub_822051A0, gamer, 0);
        if (index == 0 || index >= kGamers) continue;  // 0: this machine's player
        if (!(Call<uint32_t>(__imp__rex_sub_821E80F8, players, index) & 0xFF)) continue;
        const uint32_t player = Call<uint32_t>(__imp__rex_sub_822A3998, players, index);
        const uint32_t vehicle = IsPtr(player) ? ReadGuestU32(base, player + 48) : 0;
        const uint32_t config = IsPtr(vehicle) ? ReadGuestU32(base, vehicle + 132) : 0;
        if (!IsPtr(config)) continue;
        RoomPlayer p;
        p.number = (uint64_t(ReadGuestU32(base, gamer + 80)) << 32) | ReadGuestU32(base, gamer + 84);
        for (uint32_t c = 0; c < 16 && base[gamer + 92 + c]; ++c) p.name += char(base[gamer + 92 + c]);
        for (uint32_t slot = 0; slot < kLayerSlots; ++slot) {
            const uint32_t layer = config + 64 + kLayers + uint32_t(kLayerBytes) * slot;
            const uint32_t shape = Read16(base, layer + 16);
            if (!IsOurShape(shape) || base[layer + 19] || !IsOnlineIndex(shape - kShapeBase)) continue;
            const uint32_t decal = shape - kShapeBase;
            if (std::find(p.decals.begin(), p.decals.end(), decal) == p.decals.end()) p.decals.push_back(decal);
        }
        room.push_back(std::move(p));
    }
    if (!g_room.empty() && room.empty()) TheOnline().RoomLeft();
    g_room = std::move(room);

    if (larecomp::settings::decals_show.Get() != "friends") return;
    if (std::none_of(g_room.begin(), g_room.end(), [](const RoomPlayer& p) { return !p.decals.empty(); }))
        return;
    const larecomp::friends::View view = larecomp::friends::GetView();
    for (const RoomPlayer& p : g_room)
        if (std::any_of(view.friends.begin(), view.friends.end(),
                        [&](const larecomp::friends::Person& f) { return f.xuid == p.number; }))
            for (const uint32_t decal : p.decals) TheOnline().Friend(decal);
}

// What the window shows, taken where the game's memory may be read.
struct Window {
    std::mutex mutex;
    WindowView view;
};
Window& TheWindow() {
    static Window& w = larecomp::Leak<Window>();
    return w;
}
void PublishWindow(const uint8_t* base) {
    WindowView view;
    const uint32_t players = ReadGuestU32(base, kPlayers);
    const uint32_t player = IsPtr(players) ? Call<uint32_t>(__imp__rex_sub_822A3998, players, 0) : 0;
    const uint32_t vehicle = IsPtr(player) ? ReadGuestU32(base, player + 48) : 0;
    const uint32_t config = IsPtr(vehicle) ? ReadGuestU32(base, vehicle + 132) : 0;
    for (uint32_t slot = 0; IsPtr(config) && slot < kLayerSlots; ++slot) {
        const uint32_t layer = config + 64 + kLayers + uint32_t(kLayerBytes) * slot;
        const uint32_t shape = Read16(base, layer + 16);
        if (IsOurShape(shape) && !base[layer + 19] && IsLibraryIndex(shape - kShapeBase))
            ++view.mine[shape - kShapeBase];
    }
    for (const RoomPlayer& p : g_room) {
        RoomCar car{p.number, p.name, {}};
        for (const uint32_t decal : p.decals) car.decals.push_back({decal, TheOnline().StateOf(decal)});
        view.room.push_back(std::move(car));
    }
    Window& w = TheWindow();
    std::lock_guard<std::mutex> lock(w.mutex);
    w.view = std::move(view);
}

// Players with something to save, in the order of the room.
const RoomPlayer* Picked() {
    const RoomPlayer* first = nullptr;
    for (const RoomPlayer& p : g_room) {
        if (p.decals.empty()) continue;
        if (p.number == g_picked) return &p;
        if (!first) first = &p;
    }
    return first;
}

// ------------------------------------------------------------ the car going out

struct Export {
    bool on = false;
    uint32_t block = 0;
    std::vector<SheetLayer> layers;
    std::vector<Outgoing> pictures;
};
thread_local Export t_export;
uint32_t ScratchLayer() {
    static thread_local uint32_t scratch = 0;
    if (!scratch)
        if (auto* memory = larecomp::guest::AddressSpace()) scratch = memory->SystemHeapAlloc(32, 16);
    return scratch;
}

uint8_t SurfaceOf(const uint8_t* base, uint32_t slot) {
    uint8_t surface = 0;
    for (uint8_t s = 0; s < 5; ++s) {
        const uint32_t start = ReadGuestU32(base, kSurfaceStarts + 4 * s);
        if (slot >= start && slot < start + ReadGuestU32(base, kSurfaceCaps + 4 * s)) surface = s;
    }
    return surface;
}

// The wire number of one of our shapes; 0xFFFF (no layer) when it cannot travel.
uint16_t WireOf(uint32_t index, std::vector<Outgoing>& pictures) {
    Outgoing out;
    Decal d;
    if (IsLibraryIndex(index) && TheLibrary().ByIndex(index, d)) {
        out.wire = d.wire;
        out.hash = d.hash;
        out.known = true;
    } else if (!IsOnlineIndex(index) || !TheOnline().Source(index, out)) {
        return 0xFFFF;
    }
    for (const Outgoing& p : pictures)
        if (p.wire == out.wire) return out.wire;
    if (pictures.size() >= kMaxPerCar) return 0xFFFF;
    pictures.push_back(out);
    return out.wire;
}

}  // namespace

void ExportBegin(uint8_t*, uint32_t block) {
    t_export.on = true;
    t_export.block = block;
    t_export.layers.clear();
    t_export.pictures.clear();
}

void ExportEnd(uint8_t*, uint32_t) {
    t_export.on = false;
    if (!g_shapes_ready || t_export.pictures.empty()) return;
    TheOnline().Publish(FingerprintOf(t_export.layers), t_export.pictures);
}

void ImportDone(uint8_t* base, uint32_t block) {
    if (!g_shapes_ready) return;
    std::vector<SheetLayer> layers;
    std::vector<uint32_t> at;
    for (uint32_t slot = 0; slot < kLayerSlots; ++slot) {
        const uint32_t layer = block + kLayers + uint32_t(kLayerBytes) * slot;
        const uint16_t shape = Read16(base, layer + 16);
        if (shape == 0xFFFF || base[layer + 19]) continue;
        // Our own numbers mean something on the sender's machine only.
        if (shape >= kShapeBase + g_first_ours && shape < kShapeBase + kGroupSize) {
            Write16(base, layer + 16, uint16_t(kShapeBase + kBlankIndex));
            continue;
        }
        if (!IsWireShape(shape)) continue;
        SheetLayer l;
        l.surface = SurfaceOf(base, slot);
        std::memcpy(l.bytes.data(), base + layer, kLayerBytes);
        layers.push_back(l);
        at.push_back(layer);
    }
    if (layers.empty()) return;
    const Fingerprint car = FingerprintOf(layers);
    std::vector<uint16_t> wires;
    for (const uint32_t layer : at) {
        const uint16_t wire = Read16(base, layer + 16);
        const bool counted = std::find(wires.begin(), wires.end(), wire) != wires.end();
        uint32_t index = kBlankIndex;
        if (counted || wires.size() < kMaxPerCar) {
            if (!counted) wires.push_back(wire);
            index = TheOnline().Take(car, wire, NowMs());
        }
        Write16(base, layer + 16, uint16_t(kShapeBase + index));
    }
}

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
        if (IsOnlineIndex(index)) TheOnline().Alive(index, now);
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
    static int64_t second = 0;
    if (const int64_t now = NowMs(); now >= second) {
        second = now + 1000;
        TheOnline().SetOptions(CurrentOptions());
        WalkRoom(base);
        PublishWindow(base);
    }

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
        mcla_menu::SetGameText(kRowKey, "DECALS");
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

bool AmendEditorMenu(std::string& text) {
    if (text.find(kRowKey) != std::string::npos) return false;
    const size_t menu = text.find("<state id=\"VinylEditor\"");
    const size_t row = menu == std::string::npos ? menu : text.find("<state id=\"Create_Edit_Vinyls\"", menu);
    const size_t close = row == std::string::npos ? row : text.find("</state>", row);
    if (close == std::string::npos) return false;
    // The label must be in the string table before the menu is built.
    mcla_menu::SetGameText(kRowKey, "DECALS");
    text.insert(close + std::strlen("</state>"),
                std::string("\r\n    <state id=\"") + kRowKey + "\" desc=\"" + kRowKey +
                    "\">"
                    "\r\n      <transition event=\"uinput.action_pressed\">"
                    "\r\n        <action expr=\"game.playSound('UI_MENU_SELECT')\"></action>"
                    "\r\n        <action expr=\"garage.SetMiscColor(" + std::to_string(kRowCommand) +
                    ")\"></action>"
                    "\r\n      </transition>\r\n    </state>");
    return true;
}

bool GarageCommand(uint32_t id) {
    if (id != kRowCommand) return false;
    DecalsWindowOpen();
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

WindowView GetWindowView() {
    Window& w = TheWindow();
    std::lock_guard<std::mutex> lock(w.mutex);
    return w.view;
}

Library& MyDecals() { return TheLibrary(); }

void MyDecalsChanged() {
    std::vector<uint32_t> changed;
    TheLibrary().Scan(&changed);
    for (const uint32_t index : changed) PictureChanged(index);
}

SharedBytes WornPicture(uint32_t index) { return TheOnline().Packed(index); }

bool SaveWorn(uint32_t index, const std::string& player) {
    if (!IsOnlineIndex(index) || !TheOnline().SavingAllowed(index)) return false;
    const SharedBytes packed = TheOnline().Packed(index);
    std::vector<uint8_t> picture;
    Decal d;
    return packed && UnpackBlocks(packed->data(), packed->size(), kPictureBytes, picture) &&
           TheLibrary().Save(picture, player, d);
}

void ReportWorn(uint32_t index) { TheOnline().Report(index); }
uint64_t DownloadedSize() { return TheOnline().CacheSize(); }
void ClearDownloaded() { TheOnline().ClearCache(); }

// ------------------------------------------------------------ the DECALS page

std::string ButtonLabel(Button button) {
    const RoomPlayer* p = Picked();
    switch (button) {
        case Button::kClear:
            return "CLEAR DOWNLOADED (" + std::to_string((TheOnline().CacheSize() + (1 << 20) - 1) >> 20) + " MB)";
        case Button::kPlayer:
            return p ? "PLAYER: " + p->name : "PLAYER: NOBODY HERE HAS DECALS";
        case Button::kSave:
            return g_done.empty() ? "SAVE THIS PLAYER'S DECALS" : g_done;
        case Button::kReport:
            if (p && g_report.player == p->number) return g_report.sent ? "REPORTED" : "PRESS AGAIN TO REPORT";
            return "REPORT THIS PLAYER'S DECALS";
    }
    return "";
}

void ButtonPressed(Button button) {
    const RoomPlayer* p = Picked();
    if (button == Button::kClear) {
        TheOnline().ClearCache();
        return;
    }
    if (!p) return;
    if (button == Button::kPlayer) {
        g_done.clear();
        g_report = {};
        std::vector<uint64_t> numbers;
        for (const RoomPlayer& r : g_room)
            if (!r.decals.empty()) numbers.push_back(r.number);
        const auto at = std::find(numbers.begin(), numbers.end(), p->number);
        g_picked = numbers[size_t(at - numbers.begin() + 1) % numbers.size()];
        return;
    }
    if (button == Button::kReport) {
        const bool asked = g_report.player == p->number && !g_report.sent;
        g_report = {p->number, asked};
        if (asked)
            for (const uint32_t decal : p->decals) TheOnline().Report(decal);
        return;
    }
    g_report = {};
    size_t saved = 0, closed = 0;
    for (const uint32_t decal : p->decals) {
        if (!TheOnline().SavingAllowed(decal)) {
            ++closed;
            continue;
        }
        saved += SaveWorn(decal, p->name);
    }
    LARECOMP_APP_INFO("[decals] {} of {} decals saved, {} not allowed by their player", saved,
                      p->decals.size(), closed);
    g_done = saved    ? "SAVED " + std::to_string(saved) + " TO YOUR GARAGE"
             : closed ? "THIS PLAYER DOES NOT ALLOW IT"
                      : "NOT DOWNLOADED YET";
}

// ------------------------------------------------------------ vinyl files

namespace {
constexpr uint32_t kSectionMagic = 0x534C4344;  // "DCLS"
void Put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i)));
}
bool Get32(const uint8_t* data, size_t size, size_t& at, uint32_t& v) {
    if (size - at < 4) return false;
    v = uint32_t(data[at]) | (uint32_t(data[at + 1]) << 8) | (uint32_t(data[at + 2]) << 16) |
        (uint32_t(data[at + 3]) << 24);
    at += 4;
    return true;
}
}  // namespace

void FileSection(const std::vector<uint16_t>& shapes, std::vector<uint8_t>& out) {
    std::map<uint16_t, SharedBytes> pictures;
    for (const uint16_t shape : shapes) {
        if (!IsOurShape(shape) || pictures.contains(shape)) continue;
        const uint32_t index = shape - kShapeBase;
        Decal d;
        SharedBytes packed;
        if (IsOnlineIndex(index))
            packed = TheOnline().Packed(index);
        else if (TheLibrary().ByIndex(index, d))
            packed = TheLibrary().store().Packed(d.hash);
        if (packed) pictures[shape] = packed;
    }
    if (pictures.empty()) return;
    Put32(out, kSectionMagic);
    Put32(out, uint32_t(pictures.size()));
    for (const auto& [shape, packed] : pictures) {
        Put32(out, shape);
        Put32(out, uint32_t(packed->size()));
        out.insert(out.end(), packed->begin(), packed->end());
    }
}

std::map<uint16_t, uint16_t> ReadFileSection(const uint8_t* data, size_t size, const std::string& name) {
    std::map<uint16_t, uint16_t> out;
    size_t at = 0;
    uint32_t magic = 0, count = 0;
    if (!Get32(data, size, at, magic) || magic != kSectionMagic || !Get32(data, size, at, count)) return out;
    for (uint32_t i = 0; i < count && i < kLayerSlots; ++i) {
        uint32_t shape = 0, bytes = 0;
        if (!Get32(data, size, at, shape) || !Get32(data, size, at, bytes) || bytes > size - at) break;
        std::vector<uint8_t> picture;
        Decal d;
        if (IsOurShape(shape) && UnpackBlocks(data + at, bytes, kPictureBytes, picture) &&
            TheLibrary().Save(picture, name, d))
            out[uint16_t(shape)] = uint16_t(kShapeBase + d.index);
        at += bytes;
    }
    return out;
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

extern "C" REX_FUNC(rex_sub_82393E20) {
    const uint32_t layer = ctx.r5.u32;
    Export& e = t_export;
    const uint32_t slots = e.block + kLayers;
    if (!e.on || (ctx.r6.u32 & 0xFF) || layer < slots || layer >= slots + kLayerBytes * kLayerSlots ||
        base[layer + 19] || !IsOurShape(Read16(base, layer + 16))) {
        __imp__rex_sub_82393E20(ctx, base);
        return;
    }
    const uint32_t scratch = ScratchLayer();
    if (!scratch) {
        __imp__rex_sub_82393E20(ctx, base);
        return;
    }
    const uint16_t wire = WireOf(Read16(base, layer + 16) - kShapeBase, e.pictures);
    std::memcpy(base + scratch, base + layer, kLayerBytes);
    Write16(base, scratch + 16, wire);
    if (wire != 0xFFFF) {
        SheetLayer l;
        l.surface = SurfaceOf(base, (layer - slots) / uint32_t(kLayerBytes));
        std::memcpy(l.bytes.data(), base + scratch, kLayerBytes);
        e.layers.push_back(l);
    }
    ctx.r5.u64 = scratch;
    __imp__rex_sub_82393E20(ctx, base);
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include "decals.h"
namespace larecomp::decals {
bool AmendShapesMenu(std::string&) { return false; }
bool AmendEditorMenu(std::string&) { return false; }
bool GarageCommand(uint32_t) { return false; }
void Tick(uint8_t*) {}
void ExportBegin(uint8_t*, uint32_t) {}
void ExportEnd(uint8_t*, uint32_t) {}
void ImportDone(uint8_t*, uint32_t) {}
void ModelSeen(uint8_t*, uint32_t) {}
void FileSection(const std::vector<uint16_t>&, std::vector<uint8_t>&) {}
std::map<uint16_t, uint16_t> ReadFileSection(const uint8_t*, size_t, const std::string&) { return {}; }
std::string ButtonLabel(Button) { return ""; }
void ButtonPressed(Button) {}
}  // namespace larecomp::decals
#endif  // REXGLUE_HAS_XEO3_TARGET

#ifndef REXGLUE_HAS_XEO3_TARGET
//
// Rigged car configs: broken vinyl layers and tuning values the game cannot make.
//
// Saves passed around to "brick" online lobbies carry cars built by editing the
// save. Two kinds of damage, both sent to everyone in the session:
//
// 1. Vinyl layers that are garbage: half-floats that are NaN or infinite, and shape ids that are
// not in the game's shape catalog (41398, 35253, 44544...). The player who
// owns such a car sends it to everyone in the session, and the game takes it
// as it comes: mcCarConfig::Import (sub_82390940) reads the bitstream
// (sub_82395A50) into a CarConfig with no range check at all -- the shape id
// is 16 bits (sub_823926C0), scale and position are the raw 32 bits of two
// halves each, skew the raw 16 bits of one.
//
// A layer is 20 bytes; the CarConfig keeps 288 of them from +0x904 (the same
// offset in the save's garage block and in the network import's object):
//   +0 half scale x, +2 scale y, +4 pos x, +6 pos y, +8 u32 color,
//   +12 half skew, +14 half rotation, +16 s16 shape id (-1 = empty),
//   +18 u8 negate alpha, +19 u8 is-vector.
// The five surfaces use the slots the tables at 0x820510B0 (capacity) and
// 0x827E9770 (first slot) give, and the game keeps each surface's used slots
// first.
//
// The shape catalog (*0x828CD0F8, built by sub_8239A5D8 from
// tune/vehicle/vinyl_shapes.list): 23 groups at +96, 8 bytes each {names*,
// u16 count, u16 capacity}. A shape id is group * 1000 + index.
//
// A layer whose shape is not in the catalog, or whose scale, position, skew or
// rotation is not a finite number, is cleared the way sub_8236E2E8 clears one
// (shape -1, color -1), and the surface is packed again.
//
// 2. Tuning values the game can never make ("brick", "drift", "unflippable",
// "sticky" cars). Only values that break something are touched; every bound
// below is the game's own, checked against the 686 stock configs in
// resources/vehicle/configs (all of them inside it). The physics setup
// (sub_82361988, a3 = the CarConfig) blends every value between the stock car
// and the fully upgraded one by a percentage, and multiplies some directly:
//   +28..+40   part states: EngineState0-6, TransState0-1, SuspensionState0-1,
//              BrakeState0, TireState0 (named by sub_82398390). Each one picks a
//              percentage out of its part's 32-byte record in the mods tune
//              (sub_823849C0: record + 4 + 2 * state). Every part of every car in
//              tune/garage/*_performance.gtun has two upgrades for sale, so a state
//              is 0 (stock) .. 2 -- the garage's levels 1 .. 3, which is how the
//              notice shows them; 201
//              reads 400 bytes past the record and the blend runs far beyond
//              the upgraded car.
//   +59        EstimatedModValue (mcRacer::GetEsitmatedModValue): 0..100 once the
//              garage worked it out, -1 before that (the constructor
//              sub_82398118 and every stock config).
//   +60        signed byte, performance override: -1 (the constructor, every
//              stock config) lets the parts decide. Any other value / 100 goes to
//              sub_823618E8 as how upgraded the car is, and sub_82361988 is
//              skipped (sub_82331050, sub_82331300, sub_82332440; also read by
//              mcCarConfig::GetPerformanceValue, sub_8238EFE8). 127 is 127% of a
//              fully upgraded car: the "top speed" save code.
//   +61/62/63  signed byte / 100 multiplying the tires' grip and one more
//              factor (sub_82361988's tail). Only the constructor writes them,
//              with 100; -1, -112 or 36 come from a save editor (negative grip =
//              "sticky"/"spazz", low rear = drift).
//   +0x830     the wheel block (named by sub_82394388), per axle. RideHeight,
//              TireWidth, RimSize and TireProfile index float tables (0x820511F4,
//              0x827E98B0, flt_827E9A50[size - 12], 0x8205110C) that sub_82392F08
//              turns into the tire radius. The garage sells RideHeight 0..11,
//              TireWidth 0..16, RimSize 12..28 and TireProfile 0..13; older wheel
//              mods use a known set of codes outside that, which reads past the
//              tables into fixed data of the executable and lands on finite
//              floats. Those codes are allowed too (kRideHeightCodes and the lists
//              after it). Any other code is not: RimSize 1, say, reads the rim
//              radius 11 floats before the table, the "brick" wheel. Camber0/1 are
//              floats and only a NaN, an infinity or more than 45 degrees is put
//              back. TireOffset is left alone: the stock traffic cars carry 7 and 8.
//   +0x660     PaintType of the six paint layers, an index into the game's six
//              paint kinds (Gloss .. Enamel, sub_82399618); the bitstream allows 7.
// A value out of range is put back to the nearest one the garage sells (the
// grip factors to 100). Allowed values are never touched.
//
// Both checks run
//   - inside mcCarConfig::Import, right after the bitstream read (0x82390984):
//     every car that comes from outside -- another player's (sub_8229B4F0),
//     a Rate My Ride ride (sub_826B1C88) -- passes there before the game uses it;
//   - on the garage, only while online is on (mcla_online_enable): when the save
//     is read (vehicle_records.cpp), or at the moment online is switched on if
//     the save was read offline.
//
// The import check is the one that protects a session, and it is always on: it
// runs on the machine that RECEIVES the car, so a sender who builds the game
// without it still cannot get a broken car into anyone else's game. The garage
// check only spares the player their own crashes and tells them why; offline the
// save is the player's own business and is left exactly as it is.
//
// Another player's car is told about in the chat box, with the player's name: a
// message box has to be answered, and they are racing. The owner's game says so
// itself as well, about a garage car it fixed, because what it sends is already
// clean and nobody else can see it: a line of the player's own over the relay,
// which every game shows as a note. A car whose physics a mod changed is not one
// of those: only its driver is told, once a run, that the change does not count
// everywhere (stock_physics.cpp).
//
// The owner is told through one of the game's own message boxes,
// "UnsupportedGamerChars" (tune/ui/net/dialog.sc.xml: title msg_ol_warning,
// description msg_ol_unsupportedgamerchars, OK closes it), with what was changed
// listed under the warning ("rim size: 92 -> 28"). A garage car's notice waits
// until that car is the one being driven: fixing the 15th car of the garage says
// nothing to a player who drives the car they just bought. The box waits for the
// garage, the pause menu or the road, and never opens in a room, a race or
// a timed event. Its description entry points at our text while it
// is up and back at the game's after.
//
// Broken vinyl layers and the mod value are fixed the same way but never told as
// rigging: an honest car can carry them. Only the owner hears, of lost layers. A layer is broken here when this game
// does not have its shape, which a car built with a vinyl mod's shapes does.
//
// Registered as midasm hooks in larecomp_config.toml.
//

#include "car_guard.h"
#include "car_guard_rules.h"
#include "settings/immortal.h"
#include "online_common.h"
#include "remote_players.h"
#include "stock_physics.h"
#include "system_link.h"
#include "mc_engine/online/chat/chat.h"
#include "online_enabled.h"
#include "mc_engine/hooks/owned_cars.h"
#include "mc_engine/keyboard_native.h"  // which screen is up

#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "settings/larecomp_settings.h"
#include <rex/memory/endian.h>
#include <rex/kernel/heap.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include "larecomp_guest.h"
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/function_dispatcher.h>

REX_EXTERN(__imp__rex_sub_8229B4F0);

namespace larecomp::car_guard {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kLayersAt = 0x904;
constexpr uint32_t kLayerSize = 20;
constexpr uint32_t kLayerSlots = 288;
constexpr uint32_t kSurfaceCaps = 0x820510B0;
constexpr uint32_t kSurfaceFirst = 0x827E9770;
constexpr int kSurfaces = 5;

constexpr uint32_t kCatalogPtr = 0x828CD0F8;
constexpr uint32_t kCatalogGroups = 96;
constexpr uint32_t kCatalogGroupCount = 23;

constexpr uint32_t kProfile = 0x8288E920;      // LocalOptions
constexpr uint32_t kOwnedCount = kProfile + 1340;  // s32
constexpr uint32_t kCurrentSlot = kProfile + 1344;  // s32
constexpr uint32_t kCarVehicleName = 0x1FAD;   // char[32], "vp_aud_r8_08"
constexpr uint32_t kCarDisplayName = 0x1FCD;   // char[34], "83 GOLF/GTI"
constexpr uint32_t kCarPlate = 64 + 2055;      // char[7]

// Tuning (offsets from the CarConfig, see the top of the file).
constexpr uint32_t kPartStates = 28;
constexpr uint8_t kPartStateMax = 2;
constexpr uint32_t kEstimatedModValue = 59;
constexpr uint32_t kPerfOverride = 60;
constexpr uint8_t kPerfFromParts = 0xFF;  // -1
constexpr uint32_t kGripFactors = 61;  // 61, 62, 63
constexpr uint8_t kGripDefault = 100;
constexpr uint32_t kWheels = 64 + 2032;
constexpr uint32_t kPaintLayers = 64 + 1568;
constexpr uint32_t kPaintLayerSize = 48;
constexpr uint32_t kPaintType = 32;
constexpr uint32_t kPaintKinds = 6;

// The wheel codes a car may carry, as inclusive ranges: what the garage sells
// plus the hidden codes wheel mods use.
struct CodeRange {
  uint8_t lo, hi;
};
constexpr CodeRange kRideHeightCodes[] = {
    {0x00, 0x0B},   // +3 .. -8, sold
    {0x2A, 0x2B},   // +5, +4
    {0x2F, 0x2F},   // tall hydraulics, -8
    {0x32, 0x32}};  // tall hydraulics, stock
constexpr CodeRange kTireWidthCodes[] = {
    {0x00, 0x10},   // 195 .. 355, sold
    {0x66, 0x66},   // 0, a disc
    {0x67, 0x78}};  // 365 .. 535
constexpr CodeRange kRimSizeCodes[] = {
    {0x00, 0x00},   // tiny
    {0x0A, 0x1C}};  // 10" .. 28" (12" up is sold)
constexpr CodeRange kTireProfileCodes[] = {
    {0x00, 0x0D},   // 20 .. 85, sold
    {0x10, 0x10},   // tiny, drives on the rims
    {0x6C, 0x6C},   // 90
    {0x74, 0x74}};  // 100

// sub_82398390's part states, by what they upgrade.
constexpr const char* kPartLabel[13] = {
    "engine upgrade", "engine upgrade", "engine upgrade", "engine upgrade",
    "engine upgrade", "engine upgrade", "engine upgrade", "transmission upgrade",
    "transmission upgrade", "suspension upgrade", "suspension upgrade", "brake upgrade",
    "tire upgrade"};
// sub_82399618's paint kinds.
constexpr const char* kPaintName[kPaintKinds] = {"Gloss", "Metallic", "ColorShift",
                                                 "Pearlescent", "Matte", "Enamel"};

// UI (see browser_join.cpp / photo_export.cpp).
constexpr uint32_t kUiManagerPtr = 0x8286D804;
constexpr uint32_t kFindStateFn = 0x82691650;      // (hsm, name) -> state
// UI.ActivateAndFocus(state) (sub_821F8A58, command 14) is three calls on the
// state: vtable +108 (activate), +64 with 1 (focus), +96 with 1 (show).
constexpr uint32_t kStateActivate = 108;
constexpr uint32_t kStateFocus = 64;
constexpr uint32_t kStateShow = 96;
constexpr uint32_t kGuestNewFn = 0x82130528;
constexpr char kDialogState[] = "UnsupportedGamerChars";
constexpr char kDialogKey[] = "msg_ol_unsupportedgamerchars";

// The string manager (*0x8286D7FC). A lookup (sub_82218268) hands back the
// table entry's text itself (entry+8), however long, unless the key also has a
// buffer in the display cache at +16 (an atMap {node** buckets, u16 count},
// node {hash, char* buffer, next}). A key the table lacked when asked for has a
// 132-byte one (sub_82217CA0), a table text with <D> tags one sized to its
// expansion (sub_822184E8); the refresh (sub_822180B0) fills it without looking
// at its size. The notice keys have no <D> tags, so a cache buffer of theirs can
// only be a 132-byte one: the notice may be as long as it likes while the key
// has none, and 127 bytes when it has.
constexpr uint32_t kStringTableMgr = 0x8286D7FC;
constexpr uint32_t kMgrTable = 4;
constexpr uint32_t kMgrCache = 16;
constexpr uint32_t kEntryText = 8;
constexpr size_t kCachedTextMax = 127;
constexpr size_t kTextMax = 600;
constexpr size_t kMaxLines = 6;

// FlashNavigator (*mcUIManager + 52): its FIFO of modal message boxes, count 0..3
// (photo_album.cpp, keyboard_native.cpp). A UIMessageBox that opened sits there.
constexpr uint32_t kNavLayerCount = 263992;

// A garage car fixed when the save was read, told about once it is driven.
// The slot can move (a car sold before it), so the car is known by its names
// and plate too.
struct Pending {
  uint32_t slot = 0;
  std::string vehicle, display, plate;
  Report report;
};

// A save was read and its garage has not been checked yet (online was off).
std::atomic<bool> g_garage_unchecked{false};

std::mutex g_mutex;
std::vector<Pending>& g_garage = larecomp::Leak<std::vector<Pending>>();      // under g_mutex
std::vector<Pending>& g_fixed = larecomp::Leak<std::vector<Pending>>();  // under g_mutex: every garage car fixed, told or not

// Game thread: what the car being imported had wrong, for the call that asked for it.
thread_local Report* g_importing = nullptr;  // a Rate My Ride import may run beside the net update
using GuestMemory = rex::kernel::GuestAddressSpace;

GuestMemory* Mem() {
  return larecomp::guest::AddressSpace();
}

template <typename... Args>
uint32_t CallGuest(uint32_t fn_addr, Args... args) {
  auto* rt = REX_RUNTIME();
  PPCFunc* fn = rt ? rt->FindFunction(fn_addr).value_or(nullptr) : nullptr;
  if (!fn) return 0;
  return larecomp::guest::Call<uint32_t>(fn, static_cast<uint32_t>(args)...);
}

// ---------------------------------------------------------------- vinyl ---

bool HalfFinite(uint16_t h) { return (h & 0x7C00) != 0x7C00; }

bool ShapeKnown(GuestMemory* mem, uint16_t raw) {
  const int16_t id = static_cast<int16_t>(raw);
  if (id < 0) return false;
  const uint32_t group = static_cast<uint32_t>(id) / 1000;
  const uint32_t index = static_cast<uint32_t>(id) % 1000;
  if (group >= kCatalogGroupCount) return false;
  const uint32_t catalog = GuestRead32(mem, kCatalogPtr);
  if (!IsGuestPtr(catalog)) return true;  // not built yet: the group is all we can check
  return index < GuestRead16(mem, catalog + kCatalogGroups + 8 * group + 4);
}

bool LayerBroken(GuestMemory* mem, uint32_t layer) {
  const uint16_t shape = GuestRead16(mem, layer + 16);
  if (shape == 0xFFFF) return false;
  static constexpr uint32_t kHalves[] = {0, 2, 4, 6, 12, 14};
  for (uint32_t at : kHalves)
    if (!HalfFinite(GuestRead16(mem, layer + at))) return true;
  return !ShapeKnown(mem, shape);
}

// sub_8236E2E8's empty layer.
void ClearLayer(GuestMemory* mem, uint32_t layer) {
  for (uint32_t at = 0; at < 8; at += 2) GuestWrite16(mem, layer + at, 0);
  GuestWrite32(mem, layer + 8, 0xFFFFFFFFu);
  GuestWrite16(mem, layer + 12, 0);
  GuestWrite16(mem, layer + 14, 0);
  GuestWrite16(mem, layer + 16, 0xFFFF);
  GuestWrite8(mem, layer + 18, 0);
  GuestWrite8(mem, layer + 19, 0);
}

// Moves a surface's used layers back to its first slots, in order.
void PackSurface(GuestMemory* mem, uint32_t layers, uint32_t first, uint32_t cap) {
  uint8_t* host = mem->TranslateVirtual<uint8_t*>(layers);
  uint32_t out = first;
  for (uint32_t k = first; k < first + cap; ++k) {
    uint8_t* src = host + k * kLayerSize;
    if (src[16] == 0xFF && src[17] == 0xFF) continue;
    if (out != k) {
      std::memcpy(host + out * kLayerSize, src, kLayerSize);
      ClearLayer(mem, layers + k * kLayerSize);
    }
    ++out;
  }
}

// Clears the broken layers of the CarConfig at `cfg`.
void ScrubVinyl(GuestMemory* mem, uint32_t cfg, Report& r) {
  const uint32_t layers = cfg + kLayersAt;
  int cleared = 0;
  for (uint32_t k = 0; k < kLayerSlots; ++k) {
    const uint32_t layer = layers + k * kLayerSize;
    if (LayerBroken(mem, layer)) {
      ClearLayer(mem, layer);
      ++cleared;
    }
  }
  if (!cleared) return;
  for (int s = 0; s < kSurfaces; ++s) {
    const uint32_t cap = GuestRead32(mem, kSurfaceCaps + 4 * s);
    const uint32_t first = GuestRead32(mem, kSurfaceFirst + 4 * s);
    if (first < kLayerSlots && cap <= kLayerSlots - first) PackSurface(mem, layers, first, cap);
  }
  // An honest car has these when this game lacks a shape the owner's has (a vinyl mod). The redraw of the car's
  // vinyls crashes on such a layer (hooks/vinyl.cpp LayerShapeValid), so the stored car cannot keep it either.
  r.AddVinyls(cleared);
}

// --------------------------------------------------------------- tuning ---

std::string Num(int v) { return std::to_string(v); }

std::string Num(float f) {
  if (std::isnan(f)) return "NaN";
  if (std::isinf(f)) return f > 0 ? "inf" : "-inf";
  char buf[32];
  std::snprintf(buf, sizeof(buf), std::fabs(f) >= 1e6f ? "%.3g" : "%.1f", f);
  return buf;
}

// A code in `codes` stays; any other goes to the nearest of lo..hi, what the
// garage sells.
template <size_t N>
void FixWheelCode(GuestMemory* mem, uint32_t addr, const CodeRange (&codes)[N], uint8_t lo,
                  uint8_t hi, const char* label, Report& r) {
  uint8_t* p = mem->TranslateVirtual<uint8_t*>(addr);
  const uint8_t v = *p;
  for (const CodeRange& c : codes)
    if (v >= c.lo && v <= c.hi) return;
  const uint8_t fixed = v < lo ? lo : hi;
  *p = fixed;
  r.Add(label, Num(int(v)), Num(int(fixed)));
}

void FixCamber(GuestMemory* mem, uint32_t addr, float fallback, Report& r) {
  const uint32_t bits = GuestRead32(mem, addr);
  float f;
  std::memcpy(&f, &bits, 4);
  if (std::isfinite(f) && std::fabs(f) <= 45.0f) return;
  uint32_t out;
  std::memcpy(&out, &fallback, 4);
  GuestWrite32(mem, addr, out);
  r.Add("camber", Num(f), Num(fallback));
}

// Puts the tuning values of the CarConfig at `cfg` that the game cannot make
// back in range.
void ScrubTuning(GuestMemory* mem, uint32_t cfg, Report& r) {
  // Shown the way the garage counts them: stock is level 1, fully upgraded 3.
  for (int k = 0; k < 13; ++k) {
    uint8_t* p = mem->TranslateVirtual<uint8_t*>(cfg + kPartStates + k);
    if (*p <= kPartStateMax) continue;
    r.Add(kPartLabel[k], Num(int(*p) + 1), Num(int(kPartStateMax) + 1));
    *p = kPartStateMax;
  }
  {
    // Signed in the game (lbz + extsb).
    uint8_t* p = mem->TranslateVirtual<uint8_t*>(cfg + kEstimatedModValue);
    const int8_t v = static_cast<int8_t>(*p);
    if (v < -1 || v > 100) {
      const int8_t fixed = v < 0 ? -1 : 100;
      *p = static_cast<uint8_t>(fixed);
      // Quiet: the garage works this value out itself and only shows it; players' own cars have carried -16.
      r.AddQuiet("mod value: " + Num(int(v)) + " -> " + Num(int(fixed)), 1);
    }
  }
  {
    uint8_t* p = mem->TranslateVirtual<uint8_t*>(cfg + kPerfOverride);
    if (*p != kPerfFromParts) {
      r.Add("performance boost", Num(int(static_cast<int8_t>(*p))) + "%", "off");
      *p = kPerfFromParts;
    }
  }
  for (uint32_t k = 0; k < 3; ++k) {
    uint8_t* p = mem->TranslateVirtual<uint8_t*>(cfg + kGripFactors + k);
    if (*p == kGripDefault) continue;
    r.Add("grip", Num(int(static_cast<int8_t>(*p))) + "%", Num(int(kGripDefault)) + "%");
    *p = kGripDefault;
  }

  const uint32_t w = cfg + kWheels;
  FixCamber(mem, w + 0, -2.5f, r);  // Camber0
  FixCamber(mem, w + 4, -1.0f, r);  // Camber1
  for (uint32_t axle = 0; axle < 2; ++axle) {
    FixWheelCode(mem, w + 10 + axle, kRideHeightCodes, 0, 11, "ride height", r);
    FixWheelCode(mem, w + 12 + axle, kTireWidthCodes, 0, 16, "tire width", r);
    FixWheelCode(mem, w + 14 + axle, kRimSizeCodes, 12, 28, "rim size", r);
    FixWheelCode(mem, w + 16 + axle, kTireProfileCodes, 0, 13, "tire profile", r);
  }

  for (uint32_t k = 0; k < 6; ++k) {
    const uint32_t at = cfg + kPaintLayers + kPaintLayerSize * k + kPaintType;
    const uint32_t v = GuestRead32(mem, at);
    if (v < kPaintKinds) continue;
    GuestWrite32(mem, at, 0);
    r.Add("paint type", Num(int(v)), kPaintName[0]);
  }
}

Report Scrub(GuestMemory* mem, uint32_t cfg) {
  Report r;
  if (!mem || !IsGuestPtr(cfg)) return r;
  ScrubTuning(mem, cfg, r);
  ScrubVinyl(mem, cfg, r);
  return r;
}

// Printable ASCII of a guest string, for the message box.
std::string Printable(GuestMemory* mem, uint32_t addr, uint32_t maxlen) {
  std::string s;
  for (char ch : GuestCStr(mem, addr, maxlen))
    if (ch >= 0x20 && ch < 0x7F && !(ch == ' ' && (s.empty() || s.back() == ' '))) s += ch;
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

// The name the player knows the car by: the config's display name ("83 GOLF/GTI"),
// or the vehicle name when that is a missing string key ("!!..._shrt!!").
std::string CarName(GuestMemory* mem, uint32_t cfg) {
  std::string name = Printable(mem, cfg + kCarDisplayName, 34);
  if (name.empty() || name.rfind("!!", 0) == 0) name = Printable(mem, cfg + kCarVehicleName, 32);
  return name;
}

std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string CarNameOr(GuestMemory* mem, uint32_t cfg) {
  const std::string name = CarName(mem, cfg);
  return name.empty() ? std::string("car") : name;
}

// ------------------------------------------------------------ the dialog ---

uint32_t GuestCopy(GuestMemory* mem, std::string_view s) {
  const uint32_t p = CallGuest(kGuestNewFn, static_cast<uint32_t>(s.size() + 1));
  if (!IsGuestPtr(p)) return 0;
  uint8_t* host = mem->TranslateVirtual<uint8_t*>(p);
  std::memcpy(host, s.data(), s.size());
  host[s.size()] = 0;
  return p;
}

uint32_t GuestName(GuestMemory* mem) {
  static uint32_t name = 0;
  if (!name) name = GuestCopy(mem, kDialogState);
  return name;
}

uint32_t Hsm(GuestMemory* mem) {
  const uint32_t ui = GuestRead32(mem, kUiManagerPtr);
  if (!IsGuestPtr(ui)) return 0;
  const uint32_t root = GuestRead32(mem, ui + 52);
  return IsGuestPtr(root) ? root + 4 : 0;
}

// Modal message boxes FlashNavigator has up right now.
uint32_t OpenMessageBoxes(GuestMemory* mem) {
  const uint32_t ui = GuestRead32(mem, kUiManagerPtr);
  const uint32_t nav = IsGuestPtr(ui) ? GuestRead32(mem, ui + 52) : 0;
  if (!IsGuestPtr(nav)) return 0;
  const uint32_t n = GuestRead32(mem, nav + kNavLayerCount);
  return n <= 3 ? n : 0;
}

uint32_t KeyHash(std::string_view s) {
  uint32_t h = 0;
  for (char ch : s) {
    uint8_t c = static_cast<uint8_t>(ch);
    if (c >= 'A' && c <= 'Z') c = uint8_t(c + 32);
    h += c;
    h += h << 10;
    h ^= h >> 6;
  }
  h += h << 3;
  h ^= h >> 11;
  h += h << 15;
  return h;
}

uint32_t TableEntry(GuestMemory* mem, uint32_t hash) {
  const uint32_t mgr = GuestRead32(mem, kStringTableMgr);
  const uint32_t map = IsGuestPtr(mgr) ? GuestRead32(mem, mgr + kMgrTable) : 0;
  if (!IsGuestPtr(map)) return 0;
  const uint32_t buckets = GuestRead32(mem, map);
  const uint32_t array = GuestRead32(mem, map + 4);
  if (!buckets || !IsGuestPtr(array)) return 0;
  uint32_t node = GuestRead32(mem, array + 4 * (hash % buckets));
  for (int guard = 0; IsGuestPtr(node) && guard < 4096; ++guard, node = GuestRead32(mem, node + 8))
    if (GuestRead32(mem, node) == hash) return GuestRead32(mem, node + 4);
  return 0;
}

// True when the display cache holds a buffer for the key (sub_826BDDB0).
bool KeyCached(GuestMemory* mem, uint32_t hash) {
  const uint32_t mgr = GuestRead32(mem, kStringTableMgr);
  if (!IsGuestPtr(mgr)) return true;
  const uint32_t array = GuestRead32(mem, mgr + kMgrCache);
  const uint32_t buckets = GuestRead16(mem, mgr + kMgrCache + 4);
  if (!buckets || !IsGuestPtr(array)) return false;
  uint32_t node = GuestRead32(mem, array + 4 * (hash % buckets));
  for (int guard = 0; IsGuestPtr(node) && guard < 4096; ++guard, node = GuestRead32(mem, node + 8))
    if (GuestRead32(mem, node) == hash) return GuestRead32(mem, node + 4) != 0;
  return false;
}

// The message box's text field breaks lines on a carriage return (Flash's
// paragraph break); a line feed shows as a space.
constexpr char kBreak = '\r';

// The warning, then what was changed, one line each, inside `room` bytes.
std::string Compose(std::string_view head, const Report& r, size_t room) {
  std::string text(head);
  if (text.size() > room) text.resize(room);
  size_t shown = 0;
  for (const std::string& line : r.lines) {
    if (shown == kMaxLines) break;
    const size_t rest = r.lines.size() - shown - 1;
    // Keep room for a "+N more" line after this one when lines are left.
    const size_t reserve = rest ? 12 : 0;
    if (text.size() + 1 + line.size() + reserve > room) break;
    text += kBreak + line;
    ++shown;
  }
  if (shown < r.lines.size()) {
    const std::string more = kBreak + ("+" + std::to_string(r.lines.size() - shown)) + " more";
    if (text.size() + more.size() <= room) text += more;
  }
  return text;
}

struct Showing {
  bool active = false;
  bool seen = false;  // the message box was in FlashNavigator's queue at least once
  uint32_t entry = 0;
  uint32_t original = 0;
  uint32_t mine = 0;
  Clock::time_point since{};
};
Showing g_show;

void RestoreText(GuestMemory* mem) {
  if (g_show.entry && GuestRead32(mem, g_show.entry + kEntryText) == g_show.mine)
    GuestWrite32(mem, g_show.entry + kEntryText, g_show.original);
  g_show = Showing{};
}

// Opens the message box with `head` and the report under it. False when the
// dialog is not there to open.
bool Show(GuestMemory* mem, std::string_view head, const Report& r) {
  const uint32_t hsm = Hsm(mem);
  const uint32_t name = GuestName(mem);
  const uint32_t state = (hsm && name) ? CallGuest(kFindStateFn, hsm, name) : 0;
  const uint32_t hash = KeyHash(kDialogKey);
  const uint32_t entry = TableEntry(mem, hash);
  if (!IsGuestPtr(state) || !IsGuestPtr(entry)) {
    LARECOMP_APP_WARN("[car-guard] no '{}' dialog to show the notice in", kDialogState);
    return false;
  }
  const size_t room = KeyCached(mem, hash) ? kCachedTextMax : kTextMax;
  const std::string text = Compose(head, r, room);
  const uint32_t mine = GuestCopy(mem, text);
  if (!mine) return false;
  g_show.original = GuestRead32(mem, entry + kEntryText);
  g_show.entry = entry;
  g_show.mine = mine;
  g_show.active = true;
  g_show.seen = false;
  g_show.since = Clock::now();
  GuestWrite32(mem, entry + kEntryText, mine);
  const uint32_t vtbl = GuestRead32(mem, state);
  CallGuest(GuestRead32(mem, vtbl + kStateActivate), state);
  CallGuest(GuestRead32(mem, vtbl + kStateFocus), state, 1u);
  CallGuest(GuestRead32(mem, vtbl + kStateShow), state, 1u);
  LARECOMP_APP_INFO("[car-guard] notice asked for ({} bytes, room {})", text.size(), room);
  return true;
}

bool SameCar(GuestMemory* mem, uint32_t cfg, const Pending& p) {
  return IsGuestPtr(cfg) && GuestCStr(mem, cfg + kCarVehicleName, 32) == p.vehicle &&
         GuestCStr(mem, cfg + kCarDisplayName, 34) == p.display &&
         GuestCStr(mem, cfg + kCarPlate, 7) == p.plate;
}

uint32_t OwnedSlots(GuestMemory* mem) {
  const int32_t count = static_cast<int32_t>(GuestRead32(mem, kOwnedCount));
  const uint32_t cap = owned_cars::Cap();
  return count <= 0 ? 0 : (static_cast<uint32_t>(count) < cap ? static_cast<uint32_t>(count) : cap);
}

// The CarConfig of the garage car being driven when a mod changed its physics, once a run for each car; else 0.
uint32_t TakeModdedCar(GuestMemory* mem, larecomp::stock_physics::Standing& change) {
  static std::set<std::string>& told = larecomp::Leak<std::set<std::string>>();  // vehicle names
  if (!larecomp::OnlineEnabled() && !SystemLinkSessionUp()) return 0;
  const uint32_t cur = GuestRead32(mem, kCurrentSlot);
  if (cur >= OwnedSlots(mem)) return 0;
  const uint32_t cfg = owned_cars::CarAddress(cur);
  if (!IsGuestPtr(cfg)) return 0;
  const std::string vehicle = Lower(GuestCStr(mem, cfg + kCarVehicleName, 32));
  change = larecomp::stock_physics::StandingOf(vehicle);
  return change != larecomp::stock_physics::Standing::kNone && told.insert(vehicle).second ? cfg : 0;
}

// The report of the garage car being driven, if it has one; taken out of the
// list. Reports whose car is gone from the garage are dropped.
bool TakeCurrentCarReport(GuestMemory* mem, Pending& out) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_garage.empty()) return false;
  const int32_t cur = static_cast<int32_t>(GuestRead32(mem, kCurrentSlot));
  const uint32_t slots = OwnedSlots(mem);
  if (cur < 0 || static_cast<uint32_t>(cur) >= slots) return false;
  const uint32_t cfg = owned_cars::CarAddress(static_cast<uint32_t>(cur));
  for (auto it = g_garage.begin(); it != g_garage.end();) {
    if (SameCar(mem, cfg, *it)) {
      out = std::move(*it);
      g_garage.erase(it);
      return true;
    }
    // Still in the garage, maybe at another slot?
    bool owned = false;
    for (uint32_t s = 0; s < slots && !owned; ++s)
      owned = SameCar(mem, owned_cars::CarAddress(s), *it);
    if (!owned) {
      LARECOMP_APP_INFO("[car-guard] garage car '{}' is gone, its notice dropped", it->vehicle);
      it = g_garage.erase(it);
    } else {
      ++it;
    }
  }
  return false;
}

// Fixes the garage of the save that was last read, once, and only while online
// is on.
void CheckGarageIfOnline(GuestMemory* mem) {
  if (!g_garage_unchecked.load()) return;
  if (larecomp::cvar::GetFlagByName("mcla_online_enable") != "true") return;
  if (!g_garage_unchecked.exchange(false)) return;
  std::vector<Pending> found;
  const uint32_t slots = owned_cars::Cap();
  for (uint32_t i = 0; i < slots; ++i) {
    const uint32_t car = owned_cars::CarAddress(i);
    if (!IsGuestPtr(car)) continue;
    if (!*mem->TranslateVirtual<const uint8_t*>(car + kCarVehicleName)) continue;  // empty slot
    Report r = Scrub(mem, car);
    if (!r) continue;
    LARECOMP_APP_WARN("[car-guard] garage car {} ({}): {}", i,
                      GuestCStr(mem, car + kCarVehicleName, 32), r.Joined());
    if (!r.TellOwner()) continue;  // made safe; nothing to tell
    Pending p;
    p.slot = i;
    p.vehicle = GuestCStr(mem, car + kCarVehicleName, 32);
    p.display = GuestCStr(mem, car + kCarDisplayName, 34);
    p.plate = GuestCStr(mem, car + kCarPlate, 7);
    p.report = std::move(r);
    found.push_back(std::move(p));
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  g_fixed = found;
  g_garage = std::move(found);
}

// The room's chat lines so far (game thread).
RoomLines& Said() {
  static RoomLines& said = larecomp::Leak<RoomLines>();
  return said;
}

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

// Another player's car had to be fixed. Never a box. One chat line for that player's car in a room session, and none
// for what an honest car can carry.
void TellAboutTheirs(const std::string& player, const std::string& car, const Report& report) {
  if (!report.Spoken() || !Said().Take(player, car)) return;
  const std::string text = (player.empty() ? std::string("Someone") : player) + ": rigged " + car +
                           ", fixed before it got to you (" + report.Short() + ")";
  LARECOMP_APP_INFO("[car-guard] {}", text);
  if (larecomp::settings::online_car_guard_notice.Get()) larecomp::ChatNote(text);
}

// A race is running, paused or not: the race *0x8286EBF8, +3764.
bool Racing(GuestMemory* mem) {
  const uint32_t race = GuestRead32(mem, 0x8286EBF8);
  return IsGuestPtr(race) && *mem->TranslateVirtual<const uint8_t*>(race + 3764) != 0;
}

// Tells the room what this game fixed of the car being driven, once per car, and again when players joined
// since. A few seconds after the last one came, so that their game is there to hear it.
void TellAboutOurs(GuestMemory* mem) {
  static std::vector<std::string>& said = larecomp::Leak<std::vector<std::string>>();
  static int said_to = 0, players = 0;
  static uint32_t last_room = 0;
  const auto room = larecomp::online::room_generation.Current();
  if (last_room != room) {
    last_room = room;
    said.clear();
    said_to = players = 0;
  }
  static Clock::time_point said_at{}, joined_at{};
  const int now_players = SystemLinkSessionUp() && RoomReportsEnabled() ? larecomp::online::RemotePlayers() : 0;
  const auto now = Clock::now();
  if (now_players > players) joined_at = now;
  players = now_players;
  if (!players) {
    said.clear();
    said_to = 0;
    return;
  }
  if (players < said_to) said_to = players;
  if (now - joined_at < std::chrono::seconds(8)) return;

  const uint32_t slot = GuestRead32(mem, kCurrentSlot);
  if (slot >= OwnedSlots(mem)) return;
  const uint32_t cfg = owned_cars::CarAddress(slot);
  if (!IsGuestPtr(cfg)) return;
  const std::string car = CarNameOr(mem, cfg);
  std::vector<std::string> say;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (const Pending& fixed : g_fixed) {
      if (!fixed.report.Spoken() || !SameCar(mem, cfg, fixed)) continue;
      say.push_back("rigged " + car + ", back to street legal (" + fixed.report.Short() + ")");
      break;
    }
  }
  if (say == said) {
    if (players <= said_to || now - said_at < std::chrono::seconds(60)) return;
  }
  for (const std::string& text : say) {
    if (!larecomp::ChatCarNotice(text, room)) return;
    LARECOMP_APP_INFO("[car-guard] telling the room: {}", text);
  }
  said = say;
  said_to = players;
  said_at = now;
}

}  // namespace

void AfterSaveLoad(uint8_t* /*base*/) {
  auto* mem = Mem();
  if (!mem) return;
  {
    // A save read again replaces what the last one found.
    std::lock_guard<std::mutex> lock(g_mutex);
    g_garage.clear();
    g_fixed.clear();
  }
  g_garage_unchecked.store(true);
  CheckGarageIfOnline(mem);
}

void Tick() {
  static int frames = 0;
  static Clock::time_point ready_since{};
  static bool ready = false;
  if (++frames < 15) return;
  frames = 0;
  auto* mem = Mem();
  if (!mem) return;
  CheckGarageIfOnline(mem);  // online switched on after the save was read
  const bool in_room = SystemLinkSessionUp();
  Said().Session(in_room, NowMs(), larecomp::online::room_generation.Current());
  TellAboutOurs(mem);
  if (g_show.active) {
    const bool up = OpenMessageBoxes(mem) != 0;
    if (up && !g_show.seen) {
      g_show.seen = true;
      LARECOMP_APP_INFO("[car-guard] notice is up");
    }
    // Closed (or never opened, after a few seconds): the game's text goes back.
    if (g_show.seen && !up) {
      RestoreText(mem);
      ready = false;  // the next notice, if any, after another few seconds
    } else if (!g_show.seen && Clock::now() - g_show.since > std::chrono::seconds(5)) {
      LARECOMP_APP_WARN("[car-guard] the notice did not open");
      RestoreText(mem);
      ready = false;
    }
    return;
  }
  // In the garage or the pause menu, or on the road, outside a room, for a few seconds, so the message box does not
  // open into a screen that is going away (car_guard_rules.h).
  Moment moment;
  moment.garage = larecomp::keyboard::GarageScreenUp();
  moment.pause_menu = larecomp::keyboard::CurrentMenuState() == mcla::gpu::gbuffer::MenuState::kPause;
  moment.road = !larecomp::keyboard::MenuScreenUp();
  moment.box_up = OpenMessageBoxes(mem) != 0;
  moment.racing = Racing(mem);
  moment.timed_event = larecomp::stock_physics::InTimedEvent();
  moment.in_room = in_room;
  if (!OwnBoxMayOpen(moment)) {
    ready = false;
    return;
  }
  if (!ready) {
    ready = true;
    ready_since = Clock::now();
  }
  if (Clock::now() - ready_since < std::chrono::seconds(3)) return;
  if (!larecomp::settings::online_car_guard_notice.Get()) return;

  Pending p;
  if (TakeCurrentCarReport(mem, p)) {
    const std::string car = CarNameOr(mem, owned_cars::CarAddress(p.slot));
    if (!p.report.Spoken()) {
      Show(mem, VinylNotice(car), Report{});
    } else {
      const std::string head = "Sus ride, huh? Your " + car + " had values the game can't make. Back to street legal:";
      Show(mem, head, p.report);
      if (p.report.layers) {  // the layers get their own box after this one
        p.report.lines.clear();
        std::lock_guard<std::mutex> lock(g_mutex);
        g_garage.push_back(std::move(p));
      }
    }
    return;
  }
  using larecomp::stock_physics::Standing;
  Standing change = Standing::kNone;
  if (const uint32_t cfg = TakeModdedCar(mem, change)) {
    // Each fits kCachedTextMax with the longest name (33).
    const char* what = change == Standing::kAllowed ? " keeps its physics in this server's rooms. Goal Attack and tournaments: stock."
                       : change == Standing::kEdited ? " isn't this server's version. Rooms use the server's physics."
                                                   : " runs stock physics in rooms, Goal Attack and tournaments. Elsewhere, your way.";
    Show(mem, (change == Standing::kAllowed ? "Your " : "Sneaky! Your ") + CarNameOr(mem, cfg) + what, Report{});
  }
}

}  // namespace larecomp::car_guard

using namespace larecomp::car_guard;

// mcCarConfig::Import (sub_82390940), right after the bitstream read
// (sub_82395A50) returned: r30 = the CarConfig. Every car from outside the
// machine comes through here. The vehicle's names come later in the stream.
void Hook_CarGuardImport(PPCRegister& r30) {
  auto* mem = larecomp::car_guard::Mem();
  auto r = larecomp::car_guard::Scrub(mem, r30.u32);
  if (!r) return;
  LARECOMP_APP_WARN("[car-guard] imported car: {}", r.Joined());
  if (larecomp::car_guard::g_importing) *larecomp::car_guard::g_importing = std::move(r);
}

// Reads the car another player sent: r3 = the received description, r4 = the CarConfig it goes into (sub_82390940 inside).
extern "C" REX_FUNC(rex_sub_8229B4F0) {
  const uint32_t description = ctx.r3.u32, cfg = ctx.r4.u32;
  Report report;
  Report* const outer = g_importing;
  g_importing = &report;
  __imp__rex_sub_8229B4F0(ctx, base);
  g_importing = outer;
  auto* mem = larecomp::car_guard::Mem();
  if (report && mem)
    TellAboutTheirs(CleanName(larecomp::online::PlayerOfCar(description)), CarNameOr(mem, cfg), report);
}

#else  // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <cstdint>
#include <rex/ppc/context.h>
#include "car_guard.h"

namespace larecomp::car_guard {
void AfterSaveLoad(uint8_t*) {}
void Tick() {}
}  // namespace larecomp::car_guard
void Hook_CarGuardImport(PPCRegister& r30) {}

#endif  // REXGLUE_HAS_XEO3_TARGET

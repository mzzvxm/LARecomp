// The photo album -- the game's photo "gallery" -- and the photo-mode screens
// around it (photo mode, the Rate My Ride snapshots).
//
// A fix and a trace:
//   - while you pick the slot for a new photo, the preview is the photo you just
//     took, not the last saved one the cursor passed over;
//   - photo_ui_trace logs the UI statechart while the album scene is up.
// The gallery's speed -- every Flash movie steps once per rendered frame, so above
// 30 FPS it plays fast -- is paced in ui.cpp (ui_movie_pacing), which asks
// PhotoCaptureInProgress() and PhotoCityReturning() here to leave the capture and
// the city's return alone.
//
// RE map (default.xex, 04-05/10/2026):
//
// UI plumbing
//   *(0x8286D804)                 mcUIManager. +52 FlashNavigator. Its movie map (+60)
//                                 and the per-update movie step are mapped in ui.cpp.
//
// Statechart (tune/ui/*.sc.xml)
//   FlashNavigator + 4            the vhsm machine. +8 registered event objects (count
//                                 @+72), +76 states, +88 state map (atStringHash of the
//                                 id -> index; buckets* @+88, u16 count @+92; entry
//                                 {hash, index, next}), +263088 delayed events.
//   state                         +16 flags (0x80 active, 0x02 enabled), +20 char* id,
//                                 +32 parent, +36 next sibling, +44 first child.
//   event object                  +4 char* name ("photoAlbum", "uinput", "UI", ...),
//                                 +8 command names, +12 event names; vtbl[0] runs a
//                                 command (u16 at +2, args list at +4: {type, value,
//                                 next}).
//   sub_8268EE10(obj, idx, 3, -1) posts an event: machine vtbl[5] (sub_8221F060) ->
//                                 sub_8268EE40, which queues it or calls the dispatch,
//                                 machine vtbl[0] = sub_8221F160(machine, obj, prio,
//                                 &idx, channel).
//   sub_8268ECE0                  throwDelayedEvent.
//   sub_821F8A58                  the "UI" object's commands (Focus, ActivateAndFocus,
//                                 DeactivateAndUnfocus, ...): the argument is a state
//                                 index, no argument means the state running the
//                                 transition (r6).
//   FlashNavigator +263972        3-entry FIFO of modal message boxes (write index
//                                 +263984, read index +263988, count +263992); the
//                                 dispatch offers input to the oldest one first.
//
// Photo album (mcUIPhotoAlbum, the "PhotoAlbumScene" state)
//   sub_8263FA10                  "photoAlbum" commands (names at 0x828260D8).
//   album+456                     its UI state (UIPhotoAlbum); +56 there is the movie
//                                 context (PHOTOALBUMMOVIE, set by sub_8263E9C8).
//   album+588 / +592              snapshot vhsm phase / substate (see photo_mode.cpp).
//   album+1132 / +1136 / +1140    PreviewPicture texture, its texture reference, and the
//                                 1280x720 grcImage every JPEG is decoded into. The
//                                 texture shows that image's memory, so whatever was
//                                 decoded last -- the new snapshot or a slot -- is what
//                                 PreviewPicture shows.
//   album+1148                    the new snapshot's JPEG (409600 bytes).
//   album+1170                    "saving a snapshot": set by SaveSnapshot and
//                                 SetSavingSnapshot, cleared when it is saved
//                                 (sub_8263DCF8) or cancelled.
//   album+1180                    current slot; album+428 the album save buffer (slot n's
//                                 JPEG at +204 + 204800 * n).
//   sub_8263C8B0                  decodes the new snapshot into PreviewPicture (phase 4
//                                 of the capture). Also sets *(dword_8288B9AC)+68 = 5:
//                                 five frames of whatever sub_82304428 draws while the
//                                 capture settles.
//   sub_8263C9C8(album, slot)     decodes the slot's photo into PreviewPicture, or sets
//                                 the movie's empty_slot when the slot is empty.
//   sub_8263DFC0(album, slot)     SetPreviewPicture, run every time the cursor lands on
//                                 a slot: empty_slot, preview_letterbox, then
//                                 sub_8263C9C8.
//
// The slot picker's preview
//   In save mode (overwritemode in the movie) the highlighted slot cross-fades between
//   its thumbnail and PreviewPicture, and the big panel shows PreviewPicture unless
//   empty_slot is set. sub_8263E1E8, which builds the thumbnails, decodes the new
//   snapshot back into PreviewPicture after every slot while saving -- the game means
//   PreviewPicture to be the new photo in that mode. But SetPreviewPicture decodes the
//   highlighted slot's photo into the same image in save mode as well: the first
//   saved photo the cursor touches -- including the slot it starts on, the last one
//   viewed -- replaces the new photo, and nothing puts it back. From then on the
//   pulse in the target slot and the panel show an old photo while you pick where the
//   new one goes.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include <rex/ppc/recompiled_code.h>
#include <rex/kernel/title_runtime.h>
#include <rex/memory/mapped_ptr.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "hooks.h"
#include "hooks_internal.h"
#include "mc_engine/core/logging.h"
#include "photo_album_rules.h"

#include "larecomp_guest.h"
#include "mc_engine/modloader/modloader.h"
#include <rex/kernel/function_dispatcher.h>

REX_EXTERN(__imp__rex_sub_8268DA78);
REX_EXTERN(__imp__rex_sub_82396FB8);
REX_EXTERN(__imp__rex_sub_8238F1E8);

REX_EXTERN(__imp__rex_sub_8263CB78);  // snapshot vhsm update
REX_EXTERN(__imp__rex_sub_8263C9C8);  // decode a slot's photo into PreviewPicture
REX_EXTERN(__imp__rex_sub_8263C8B0);  // decode the new snapshot into PreviewPicture
REX_EXTERN(__imp__rex_sub_825EE0E0);  // swf: set an int variable
REX_EXTERN(__imp__rex_sub_8221F160);  // FlashNavigator dispatch
REX_EXTERN(__imp__rex_sub_8268EE40);  // vhsm post
REX_EXTERN(__imp__rex_sub_8268ECE0);  // vhsm throwDelayedEvent
REX_EXTERN(__imp__rex_sub_821F8A58);  // "UI" commands
REX_EXTERN(__imp__rex_sub_8263FA10);  // "photoAlbum" commands

namespace {

constexpr uint32_t kUiManagerPtr   = 0x8286D804;
constexpr uint32_t kMgrNavigator   = 52;

constexpr uint32_t kMachineObjects     = 8;
constexpr uint32_t kMachineObjectCount = 72;
constexpr uint32_t kMachineStates      = 76;
constexpr uint32_t kMachineStateMap    = 88;

constexpr uint32_t kStateFlags     = 16;
constexpr uint32_t kStateName      = 20;
constexpr uint32_t kStateActive    = 0x80;

constexpr uint32_t kNavLayers      = 263972;
constexpr uint32_t kNavLayerRead   = 263988;
constexpr uint32_t kNavLayerCount  = 263992;

constexpr uint32_t kAlbumUiState         = 456;
constexpr uint32_t kUiStateContext       = 56;
constexpr uint32_t kAlbumSavingSnapshot  = 1170;
constexpr uint32_t kAlbumPreviewImage    = 1140;  // the grcImage PreviewPicture shows
constexpr uint32_t kAlbumServerCount     = 1208;
constexpr uint32_t kAlbumSlotBits        = 860;
constexpr uint32_t kAlbumServerMode      = 1225;
constexpr uint32_t kStrEmptySlot         = 0x82090598;  // "empty_slot"
constexpr uint32_t kCaptureFadePtr       = 0x8288B9AC;  // +68: frames sub_82304428 draws
constexpr uint32_t kCaptureFadeFrames    = 68;

uint32_t R32(const uint8_t* base, uint32_t ea) { return ea ? ReadGuestU32(base, ea) : 0; }
uint16_t R16(const uint8_t* base, uint32_t ea) {
    return ea ? uint16_t((uint32_t(base[ea]) << 8) | base[ea + 1]) : 0;
}

// A guest C string, or "" when the pointer is null or the bytes are not text.
std::string GuestString(const uint8_t* base, uint32_t ea, size_t max = 48) {
    if (ea < 0x10000u) return {};
    const char* s = reinterpret_cast<const char*>(base + ea);
    size_t n = 0;
    while (n < max && s[n]) {
        const unsigned char c = static_cast<unsigned char>(s[n]);
        if (c < 0x20 || c > 0x7E) return {};
        ++n;
    }
    return std::string(s, n);
}

std::string Hex(uint32_t v) {
    char buf[12];
    std::snprintf(buf, sizeof(buf), "%08X", v);
    return buf;
}

// rage::atStringHash (sub_821C9790): one-at-a-time over the lower-cased name.
uint32_t AtStringHash(std::string_view s) {
    uint32_t h = 0;
    for (char ch : s) {
        uint8_t c = static_cast<uint8_t>(ch);
        if (c >= 'A' && c <= 'Z') c = uint8_t(c + 32);
        else if (c == '\\') c = '/';
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

uint32_t Navigator(const uint8_t* base) {
    const uint32_t mgr = R32(base, kUiManagerPtr);
    return mgr ? R32(base, mgr + kMgrNavigator) : 0;
}

// The machine's state with this id (sub_82691650), 0 when there is none.
uint32_t FindState(const uint8_t* base, uint32_t machine, std::string_view id) {
    const uint32_t buckets = R32(base, machine + kMachineStateMap);
    const uint16_t count = R16(base, machine + kMachineStateMap + 4);
    const uint32_t states = R32(base, machine + kMachineStates);
    if (!buckets || !count || !states) return 0;
    const uint32_t hash = AtStringHash(id);
    for (uint32_t e = R32(base, buckets + 4 * (hash % count)), guard = 0; e && guard < 256;
         e = R32(base, e + 8), ++guard) {
        if (R32(base, e) != hash) continue;
        const uint32_t index = R32(base, e + 4);
        return index < 0x10000u ? R32(base, states + 4 * index) : 0;
    }
    return 0;
}

std::string StateName(const uint8_t* base, uint32_t state) {
    std::string name = state ? GuestString(base, R32(base, state + kStateName), 64) : "";
    return name.empty() ? Hex(state) : name;
}

// The album's UI state (album+456), as last seen by the snapshot vhsm update
// (sub_8263CB78, render thread); +132 there is the capture phase.
std::atomic<uint32_t> g_album_ui_state{0};
constexpr uint32_t kCapturePhase = 132;

// --------------------------------------------------------------------------
// Statechart trace (photo_ui_trace)
// --------------------------------------------------------------------------

// Only while PhotoAlbumScene is active: photo mode, the album, the Rate My Ride
// snapshots and their dialogs all live under it.
bool Tracing(const uint8_t* base) {
    if (!larecomp::settings::photo_ui_trace.Get()) return false;
    // Posts also come from the render thread (the capture), hence the atomics.
    static std::atomic<uint32_t> cached_machine{0};
    static std::atomic<uint32_t> scene{0};
    const uint32_t nav = Navigator(base);
    if (!nav) return false;
    const uint32_t machine = nav + 4;
    if (machine != cached_machine.load(std::memory_order_relaxed)) {
        scene.store(FindState(base, machine, "PhotoAlbumScene"), std::memory_order_relaxed);
        cached_machine.store(machine, std::memory_order_relaxed);
    }
    const uint32_t s = scene.load(std::memory_order_relaxed);
    return s && (R32(base, s + kStateFlags) & kStateActive);
}

std::string EventName(const uint8_t* base, uint32_t obj, uint32_t idx) {
    std::string name = GuestString(base, R32(base, obj + 4), 32);
    if (name.empty()) name = Hex(obj);
    std::string ev;
    const uint32_t table = R32(base, obj + 12);
    if (table && idx < 128) ev = GuestString(base, R32(base, table + 4 * idx), 40);
    if (ev.empty()) ev = "#" + std::to_string(idx);
    return name + "." + ev;
}

std::string CommandName(const uint8_t* base, uint32_t obj, uint32_t cmd) {
    std::string name = GuestString(base, R32(base, obj + 4), 32);
    std::string c;
    const uint32_t table = R32(base, obj + 8);
    if (table && cmd < 128) c = GuestString(base, R32(base, table + 4 * cmd), 40);
    if (c.empty()) c = "#" + std::to_string(cmd);
    return name + "." + c;
}

std::string LayerFifo(const uint8_t* base, uint32_t nav) {
    const uint32_t count = R32(base, nav + kNavLayerCount);
    if (!count) return "[]";
    std::string out = "[";
    uint32_t read = R32(base, nav + kNavLayerRead);
    for (uint32_t i = 0; i < count && i < 3; ++i) {
        read = (read + 1) % 3;
        if (i) out += ", ";
        out += StateName(base, R32(base, nav + kNavLayers + 4 * read));
    }
    return out + "]";
}

// Analog input arrives every frame while a stick is held, and the held-button
// repeats ("uinput.action") many times a second: both would drown the rest.
bool NoisyEvent(const std::string& ev) {
    return ev.find("Analog") != std::string::npos || ev == "uinput.action" ||
           ev == "uinput.cancel" || ev.find(".#") != std::string::npos;
}

// The showroom's X transition hides the movie and sets EXITGARAGE_TESTDRIVE.
// Consume a refused press before either action runs. A later refusal would
// leave the pause menu and the garage script in different modes.
bool RefuseTestDrive(const uint8_t* base, uint32_t machine, uint32_t obj, uint32_t index) {
    if (!obj || !index || R32(base, machine - 4 + kNavLayerCount)) return false;
    const uint32_t i = R32(base, index) & 0xFFFFu;
    const uint32_t events = R32(base, obj + 12);
    if (!events || i >= 128 || GuestString(base, R32(base, events + i * 4)) != "x_pressed" ||
        GuestString(base, R32(base, obj + 4)) != "uinput") return false;
    const uint32_t menu = FindState(base, machine, "GarageShowroom");
    if (!menu || !(R32(base, menu + kStateFlags) & kStateActive)) return false;

    // Follow Garage_TransitionToTestDrive (826A6330) from the current row
    // through its data value to the selected stock config.
    using larecomp::guest::Call;
    auto* runtime = REX_RUNTIME();
    const uint32_t vt = R32(base, menu);
    if (!runtime || !vt) return false;
    auto* current = runtime->FindFunction(R32(base, vt + 328)).value_or(nullptr);
    const uint32_t row = Call<uint32_t>(current, menu);
    if (!row) return false;
    const uint32_t value = Call<uint32_t>(__imp__rex_sub_8268DA78, row, 0x820B9190u, 0u);
    if (!value) return false;
    const uint32_t record = Call<uint32_t>(__imp__rex_sub_82396FB8, R32(base, value + 4));
    const uint32_t config = record ? R32(base, record + 100) : 0;
    if (!config) return false;

    // As in the car loader, resolve the config to a roster index first.
    constexpr uint32_t roster = 0x828CD0A8;
    const uint32_t model = Call<uint32_t>(__imp__rex_sub_8238F1E8, config);
    const uint32_t entries = R32(base, roster);
    if (!entries || model >= R16(base, roster + 4)) return false;
    const auto name = GuestString(base, R32(base, entries + model * 104), 32);
    const auto capacity = [base](uint32_t heap) {
        return uint64_t(R32(base, heap + 16)) * R32(base, heap + 24);
    };
    const char* problem = mc::modloader::CheckTestDrive(name, capacity(0x82830B50) + capacity(0x82830C10));
    if (!problem) return false;
    MC_WARN("[car-wait] cannot test drive {}: {}. Staying in the showroom", name, problem);
    return true;
}

}  // namespace

// TakePicture (phase 6) until the grab is done (phase 3).
// The Snapshot state remains active while a message box covers it.
bool PhotoSnapShotActive(const uint8_t* base) {
    const uint32_t nav = Navigator(base);
    if (!nav) return false;
    const uint32_t state = FindState(base, nav + 4, "SnapShot");
    return state && (R32(base, state + kStateFlags) & kStateActive);
}

// Photo mode itself (the "SnapShot" state) with no message box over it.
bool PhotoSnapShotInFront(const uint8_t* base) {
    const uint32_t nav = Navigator(base);
    return nav && !R32(base, nav + kNavLayerCount) && PhotoSnapShotActive(base);
}

// The garage's free car view uses its own UI state and no menu movie.
bool GarageSpinInFront(const uint8_t* base) {
    const uint32_t nav = Navigator(base);
    if (!nav || R32(base, nav + kNavLayerCount)) return false;
    const uint32_t state = FindState(base, nav + 4, "GarageSpinMode");
    return state && (R32(base, state + kStateFlags) & kStateActive);
}

// The page of the garage's vinyl editor in front, with no message box on top of it.
larecomp::prompts::VinylPage VinylPageInFront(const uint8_t* base) {
    using larecomp::prompts::VinylPage;
    const uint32_t nav = Navigator(base);
    if (!nav || R32(base, nav + kNavLayerCount)) return VinylPage::None;
    static constexpr std::pair<const char*, VinylPage> kPages[] = {{"Vinyl_Layer_Edit", VinylPage::Edit},
                                                                   {"Vinyl_Group_Edit", VinylPage::Edit},
                                                                   {"Vinyl_Shapes", VinylPage::Shapes},
                                                                   {"VinylLayerSelect", VinylPage::Layers}};
    for (const auto& [id, page] : kPages) {
        const uint32_t state = FindState(base, nav + 4, id);
        if (state && (R32(base, state + kStateFlags) & kStateActive)) return page;
    }
    return VinylPage::None;
}

// The replay viewer, with no message box on top of it.
bool ReplayViewerInFront(const uint8_t* base) {
    const uint32_t nav = Navigator(base);
    if (!nav || R32(base, nav + kNavLayerCount)) return false;
    const uint32_t state = FindState(base, nav + 4, "Replay");
    return state && (R32(base, state + kStateFlags) & kStateActive);
}

bool PhotoCaptureInProgress(const uint8_t* base) {
    const uint32_t state = g_album_ui_state.load(std::memory_order_relaxed);
    if (!state) return false;
    const uint32_t phase = R32(base, state + kCapturePhase);
    return phase == 6 || phase == 3;
}

bool PhotoUiTracing(const uint8_t* base) {
    return Tracing(base);
}

// Discarding a photo runs photoAlbum.EnableCity: from that update the city draws
// again and resolves its scene (1280x720, tiled) into 0x06ACD000 -- the memory the
// full-screen photo, a linear 1280x720 texture, is read from. The album movie hides
// the photo when it next steps. Held to 30 steps a second, that step could come one
// rendered frame after the city's first, and that frame showed the photo read over
// the scene: a green mosaic (the renderer's resolve memory showed it, logs 435, 437,
// 444; none in 22 discards with ui_movie_pacing=NONE, log 445). So for
// a tenth of a second after EnableCity the movie steps every update, as the capture
// does.
namespace {
std::atomic<int64_t> g_city_return_until_ns{0};

int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
}  // namespace

bool PhotoCityReturning() {
    return NowNs() < g_city_return_until_ns.load(std::memory_order_relaxed);
}

// The snapshot vhsm update (r3 = album+456). Only remembered here, for
// PhotoCaptureInProgress; photo_mode.cpp's Hook_PhotoModeCapture runs inside it.
extern "C" REX_FUNC(rex_sub_8263CB78) {
    g_album_ui_state.store(ctx.r3.u32, std::memory_order_relaxed);
    __imp__rex_sub_8263CB78(ctx, base);
}

// ---------------------------------------------------------------------------
// The slot picker's preview
// ---------------------------------------------------------------------------

// PreviewPicture's memory set to transparent black: the highlighted empty slot then
// fades between its camera icon and nothing.
static void WipePreviewPicture(uint8_t* base, uint32_t album) {
    const uint32_t image = R32(base, album + kAlbumPreviewImage);
    if (!image) return;
    const uint32_t height = R16(base, image + 2);
    const uint32_t pitch = R16(base, image + 12);
    const uint32_t pixels = R32(base, image + 16);
    // 1280x720, four bytes a pixel; anything far from that is not this image.
    if (!pixels || !height || height > 2048 || !pitch || pitch > 8192) return;
    std::memset(rex::memory::GuestPtr<uint8_t*>(base, pixels), 0, size_t(pitch) * height);
    if (Tracing(base)) MC_INFO("[photo-ui] empty slot: the preview picture at {:08X} is wiped ({}x{} bytes)", pixels, pitch, height);
}

// sub_8263C9C8(album, slot): show the slot's photo in PreviewPicture. While a new
// photo is waiting for its slot, keep the new photo there instead, and keep the
// panel showing it (empty_slot 0) rather than the empty-slot logo.
extern "C" REX_FUNC(rex_sub_8263C9C8) {
    const uint32_t album = ctx.r3.u32;
    const uint32_t slot = ctx.r4.u32;
    if (album && larecomp::photo_album::WipePreview(
                     base[album + kAlbumSavingSnapshot] != 0,
                     larecomp::photo_album::SlotEmpty(base[album + kAlbumServerMode] != 0, R32(base, album + kAlbumServerCount),
                                                      R32(base, album + kAlbumSlotBits), slot))) {
        WipePreviewPicture(base, album);
    }
    if (!larecomp::settings::photo_album_keep_new_preview.Get() || !album ||
        !base[album + kAlbumSavingSnapshot]) {
        __imp__rex_sub_8263C9C8(ctx, base);
        return;
    }

    // sub_8263C8B0 also asks for the five settle frames the capture uses; moving the
    // cursor is not a capture, so that request is put back as it was.
    const uint32_t fade = R32(base, kCaptureFadePtr);
    const uint32_t fade_frames = fade ? R32(base, fade + kCaptureFadeFrames) : 0;
    ctx.r3.u64 = album;
    __imp__rex_sub_8263C8B0(ctx, base);
    if (fade) WriteGuestU32(base, fade + kCaptureFadeFrames, fade_frames);

    const uint32_t movie = R32(base, album + kAlbumUiState + kUiStateContext);
    if (movie) {
        ctx.r3.u64 = movie;
        ctx.r4.u64 = kStrEmptySlot;
        ctx.r5.u64 = 0;
        __imp__rex_sub_825EE0E0(ctx, base);
    }

    if (Tracing(base))
        MC_INFO("[photo-ui] slot picker on slot {}: the preview keeps the new photo", slot);
}

// ---------------------------------------------------------------------------
// Trace
// ---------------------------------------------------------------------------

// FlashNavigator's dispatch: (machine, obj, prio, &idx, channel). Every event is
// dispatched once per channel; channel 0 is enough to follow the flow.
extern "C" REX_FUNC(rex_sub_8221F160) {
    if (int8_t(ctx.r7.u8) == 0 && Tracing(base)) {
        const uint32_t machine = ctx.r3.u32;
        uint32_t idx = R32(base, ctx.r6.u32);
        if (idx > 0xFFFFu) idx &= 0xFFFFu;
        const std::string ev = EventName(base, ctx.r4.u32, idx);
        if (!NoisyEvent(ev))
            MC_INFO("[photo-ui] dispatch {} layers={}", ev, LayerFifo(base, machine - 4));
    }
    if (int8_t(ctx.r7.u8) == 0 && RefuseTestDrive(base, ctx.r3.u32, ctx.r4.u32, ctx.r6.u32)) {
        ctx.r3.u64 = 1;
        return;
    }
    if (int8_t(ctx.r7.u8) == 0) VehicleSortOnEvent(ctx, base);
    if (int8_t(ctx.r7.u8) == 0) PhotoStillOnEvent(ctx, base);
    __imp__rex_sub_8221F160(ctx, base);
}

// Post: (machine, obj, prio, idx, channel, immediate).
extern "C" REX_FUNC(rex_sub_8268EE40) {
    if (ctx.r8.u8 == 0 && Tracing(base)) {  // the immediate re-posts repeat the queued one
        const std::string ev = EventName(base, ctx.r4.u32, ctx.r6.u32);
        if (!NoisyEvent(ev))
            MC_INFO("[photo-ui] post {} from {:08X}", ev, uint32_t(ctx.lr));
    }
    __imp__rex_sub_8268EE40(ctx, base);
}

// throwDelayedEvent: (machine, idx | object index << 16, delay in f1).
extern "C" REX_FUNC(rex_sub_8268ECE0) {
    if (Tracing(base)) {
        const uint32_t machine = ctx.r3.u32;
        const uint32_t packed = ctx.r4.u32;
        const uint32_t index = packed >> 16;
        const uint32_t obj = index < R32(base, machine + kMachineObjectCount)
                                 ? R32(base, machine + kMachineObjects + 4 * index)
                                 : 0;
        MC_INFO("[photo-ui] post-delayed {} in {:.2f}s from {:08X}",
                obj ? EventName(base, obj, packed & 0xFFFFu) : Hex(packed), ctx.f1.f64,
                uint32_t(ctx.lr));
    }
    __imp__rex_sub_8268ECE0(ctx, base);
}

// "UI" commands: (obj, machine, cmd, current state).
extern "C" REX_FUNC(rex_sub_821F8A58) {
    if (Tracing(base)) {
        const uint32_t machine = ctx.r4.u32;
        const uint32_t cmd = ctx.r5.u32;
        const uint32_t arg = R32(base, cmd + 4);
        std::string target;
        if (arg) {
            const uint32_t index = R32(base, arg + 4);
            const uint32_t states = R32(base, machine + kMachineStates);
            target = index < 0x10000u && states ? StateName(base, R32(base, states + 4 * index))
                                                : "#" + std::to_string(index);
        } else {
            target = "self " + StateName(base, ctx.r6.u32);
        }
        MC_INFO("[photo-ui] {}({}) layers={}", CommandName(base, ctx.r3.u32, R16(base, cmd + 2)),
                target, LayerFifo(base, machine - 4));
    }
    __imp__rex_sub_821F8A58(ctx, base);
}

// "photoAlbum" commands: (obj, ?, cmd). photo_export.cpp sees each one first: it keeps
// the EXPORT ALBUM texts in place and takes UploadPhoto over.
extern "C" REX_FUNC(rex_sub_8263FA10) {
    const uint16_t cmd = R16(base, ctx.r5.u32 + 2);
    const std::string name = CommandName(base, ctx.r3.u32, cmd);
    if (Tracing(base))
        MC_INFO("[photo-ui] {}", name);
    if (name == "photoAlbum.EnableCity")
        g_city_return_until_ns.store(NowNs() + 100'000'000, std::memory_order_relaxed);

    // The export calls guest code through ctx; the game's handler gets its arguments back.
    const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64;
    if (PhotoAlbumExportCommand(ctx, base, cmd)) return;
    ctx.r3.u64 = r3;
    ctx.r4.u64 = r4;
    ctx.r5.u64 = r5;
    ctx.r6.u64 = r6;
    __imp__rex_sub_8263FA10(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET

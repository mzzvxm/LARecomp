// EXPORT PHOTO: a seventh prompt in photo mode's bar (X) that saves the picture on
// screen, without the game's UI, as a PNG. The game's own TAKE PHOTO copies the frame
// into a 1280x720 JPEG for the save; this one is the renderer's picture at its own size
// (1280x720 times the render scale), lossless.
//
// How it works (default.xex):
//   sub_8220F040(ui, 7)          game.setPrompt for photo mode: six {icon, string key}
//                                pairs at 0x82906D64 (filled by sub_827B51B0: Snap Photo,
//                                Cancel, Photo Album, Rotate, Zoom, Pan), handed to the
//                                prompt widget (sub_8262FFE0(widget, pairs, count)). The
//                                first pair is drawn rightmost.
//   uinput.x_pressed             free in the "SnapShot" state (A takes, B leaves, Y opens
//                                the album).
// The picture: the renderer hides the UI layer it keeps apart from the scene
// (gpu.h HideUiForStill), a few updates pass, then the trailer toolkit's one-frame capture
// (CaptureStillRequest) writes the PNG and the UI comes back.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>

#include "hooks_internal.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "mc_engine/menus/menu_items.h"

#if defined(LARECOMP_HAS_GPU)
#include "gpu/gpu.h"
#endif

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kPromptPhotoMode = 7;
constexpr uint32_t kPhotoPrompts = 0x82906D64;  // the game's six pairs
constexpr uint32_t kPhotoPromptCount = 6;
constexpr uint32_t kIconX = 3;
constexpr uint32_t kStringTableMgr = 0x8286D7FC;
constexpr uint32_t kMgrLanguage = 0x1C;

// Updates between hiding the UI and the capture: the renderer starts keeping the UI
// apart on the frame after it is asked to.
constexpr int kSettleUpdates = 8;
constexpr auto kCaptureTimeout = std::chrono::seconds(10);
constexpr uint64_t kStillIdBase = uint64_t(1) << 62;  // apart from the Director's ids

struct LangText {
    const char* button;
};
// en es fr de it pt
constexpr LangText kText[] = {
    {"EXPORT PHOTO"},
    {"EXPORTAR FOTO"},
    {"EXPORTER PHOTO"},
    {"FOTO EXPORTIEREN"},
    {"ESPORTA FOTO"},
    {"EXPORTAR FOTO"},
};

// All of this is touched by the game's UI thread only.
enum class Phase { kIdle, kSettling, kCapturing };
Phase g_phase = Phase::kIdle;
int g_settle = 0;
uint64_t g_still_id = kStillIdBase;
std::chrono::steady_clock::time_point g_since;
uint32_t g_guest = 0;         // the label key (16 bytes), then seven pairs

bool Available() {
#if defined(LARECOMP_HAS_GPU)
    return mcla::gpu::Enabled();
#else
    return false;
#endif
}

void HideUi(bool hidden) {
#if defined(LARECOMP_HAS_GPU)
    mcla::gpu::HideUiForStill(hidden);
#else
    (void)hidden;
#endif
}

// Pictures\LARecomp\MCLA_20261214_183000.png, with _2, _3... when it is taken.
std::string NewPhotoPath() {
    const std::string dir_utf8 = PhotoExportDirUtf8();
    const fs::path dir(std::u8string(dir_utf8.begin(), dir_utf8.end()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return {};
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char stamp[32] = {};
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tm);
    for (int n = 1; n < 100; ++n) {
        char name[64] = {};
        if (n == 1) std::snprintf(name, sizeof(name), "MCLA_%s.png", stamp);
        else std::snprintf(name, sizeof(name), "MCLA_%s_%d.png", stamp, n);
        const fs::path path = dir / name;
        if (!fs::exists(path, ec)) {
            const std::u8string u = path.u8string();
            return std::string(u.begin(), u.end());
        }
    }
    return {};
}

const LangText& TextFor(const uint8_t* base) {
    const uint32_t mgr = ReadGuestU32(base, kStringTableMgr);
    const uint32_t lang = mgr ? ReadGuestU32(base, mgr + kMgrLanguage) : 0;
    return kText[lang < 6 ? lang : 0];
}

void Finish() {
    HideUi(false);
    g_phase = Phase::kIdle;
}

}  // namespace

void PhotoStillPrompts(PPCContext& ctx, uint8_t* base) {
    if (ctx.r4.u32 != kPhotoPrompts || ctx.r5.u32 != kPhotoPromptCount || !Available()) return;
    if (!g_guest) {
        auto* memory = larecomp::guest::AddressSpace();
        g_guest = memory ? memory->SystemHeapAlloc(16 + 8 * (kPhotoPromptCount + 1), 16) : 0;
        if (!g_guest) return;
    }
    const uint32_t key = g_guest;
    const uint32_t pairs = g_guest + 16;
    constexpr char kKey[16] = "LAR_PHOTO_EXP";
    std::memcpy(base + key, kKey, sizeof(kKey));

    // Every time: a language switch rebuilds the table.
    const PPCContext saved = ctx;
    mcla_menu::SetGameText(kKey, TextFor(base).button);
    ctx = saved;

    // Ours goes second: left of SNAP PHOTO.
    std::memcpy(base + pairs, base + kPhotoPrompts, 8);
    WriteGuestU32(base, pairs + 8, kIconX);
    WriteGuestU32(base, pairs + 12, key);
    std::memcpy(base + pairs + 16, base + kPhotoPrompts + 8, 8 * (kPhotoPromptCount - 1));
    ctx.r4.u64 = pairs;
    ctx.r5.u64 = kPhotoPromptCount + 1;
}

void PhotoStillOnEvent(PPCContext& ctx, uint8_t* base) {
    if (g_phase == Phase::kSettling || g_phase == Phase::kCapturing || !Available()) return;
    const uint32_t obj = ctx.r4.u32;
    if (!obj) return;
    const uint32_t name = ReadGuestU32(base, obj + 4);
    const uint32_t table = ReadGuestU32(base, obj + 12);
    const uint32_t index = ReadGuestU32(base, ctx.r6.u32) & 0xFFFFu;
    if (!name || !table || index >= 128) return;
    const uint32_t event = ReadGuestU32(base, table + 4 * index);
    if (!event || std::strcmp(reinterpret_cast<const char*>(base + name), "uinput") != 0) return;
    if (std::strcmp(reinterpret_cast<const char*>(base + event), "x_pressed") != 0) return;
    if (!PhotoSnapShotInFront(base)) return;

    HideUi(true);
    g_settle = kSettleUpdates;
    g_phase = Phase::kSettling;
}

void PhotoStillTick(PPCContext& ctx, uint8_t* base) {
    switch (g_phase) {
        case Phase::kIdle:
            return;
        case Phase::kSettling: {
            if (--g_settle > 0) return;
            mc::cinematic::StillRequest request;
            request.id = ++g_still_id;
            request.path = NewPhotoPath();
            std::string why = "the export folder cannot be used";
            if (request.path.empty() || !mc::cinematic::CaptureStillRequest(request, &why)) {
                LARECOMP_APP_WARN("[photo-still] not exported: {}", why);
                Finish();
                return;
            }
            g_since = std::chrono::steady_clock::now();
            g_phase = Phase::kCapturing;
            return;
        }
        case Phase::kCapturing: {
            mc::cinematic::StillResult result;
            if (mc::cinematic::CaptureStillPoll(g_still_id, &result)) {
                if (result.ok)
                    LARECOMP_APP_INFO("[photo-still] {}x{} saved to {}", result.width, result.height, result.path);
                else
                    LARECOMP_APP_WARN("[photo-still] not exported: {}", result.error);
                Finish();
            } else if (std::chrono::steady_clock::now() - g_since > kCaptureTimeout) {
                LARECOMP_APP_WARN("[photo-still] not exported: the capture never finished");
                Finish();
            }
            return;
        }
    }
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>
#include "hooks_internal.h"

void PhotoStillPrompts(PPCContext&, uint8_t*) {}
void PhotoStillOnEvent(PPCContext&, uint8_t*) {}
void PhotoStillTick(PPCContext&, uint8_t*) {}
#endif  // REXGLUE_HAS_XEO3_TARGET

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
// (CaptureStillRequest) writes the PNG and the UI comes back. In a window that is not 16:9 the
// renderer's picture is out of shape until it is presented, so the request names the shape
// it is shown at (display/picture_shape.h). A message box then says
// where it went: a state added to photo/dialog.sc.xml (AmendPhotoDialog).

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
#include "mc_engine/display/ultrawide.h"
#include "mc_engine/menus/menu_items.h"
#include "mc_engine/input/camera_prompt_core.h"
#include "mc_engine/keyboard_native.h"

REX_EXTERN(__imp__rex_sub_8262FFE0);  // prompt widget: (this, entries, count)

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

// The message box AmendPhotoDialog adds, and the string-table keys it reads.
constexpr const char* kNoticeState = "LarPhotoExport";
constexpr const char* kNoticeTitleKey = "LAR_PHOTO_NOTICE_TITLE";
constexpr const char* kNoticeTextKey = "LAR_PHOTO_NOTICE_TEXT";
constexpr uint32_t kUiManagerPtr = 0x8286D804;
constexpr uint32_t kFindStateFn = 0x82691650;  // (hsm, name) -> state
// UI.ActivateAndFocus(state) is three calls on the state (online/car_guard.cpp).
constexpr uint32_t kStateActivate = 108;
constexpr uint32_t kStateFocus = 64;
constexpr uint32_t kStateShow = 96;

struct LangText {
    const char* button;  // the prompt and the box's title
    const char* saved;
    const char* failed;
};
// en es fr de it pt
constexpr LangText kText[] = {
    {"EXPORT PHOTO", "PHOTO SAVED!", "THE PHOTO COULD NOT BE SAVED."},
    {"EXPORTAR FOTO", "FOTO GUARDADA!", "NO SE PUDO GUARDAR LA FOTO."},
    {"EXPORTER PHOTO", "PHOTO ENREGISTREE!", "IMPOSSIBLE D'ENREGISTRER LA PHOTO."},
    {"FOTO EXPORTIEREN", "FOTO GESPEICHERT!", "DAS FOTO KONNTE NICHT GESPEICHERT WERDEN."},
    {"ESPORTA FOTO", "FOTO SALVATA!", "IMPOSSIBILE SALVARE LA FOTO."},
    {"EXPORTAR FOTO", "FOTO SALVA!", "NAO FOI POSSIVEL SALVAR A FOTO."},
};

// All of this is touched by the game's UI thread only.
enum class Phase { kIdle, kSettling, kCapturing };
Phase g_phase = Phase::kIdle;
std::string g_notice;  // what the box is to say, shown on the next tick
int g_settle = 0;
uint64_t g_still_id = kStillIdBase;
std::chrono::steady_clock::time_point g_since;
uint32_t g_guest = 0;         // the label key (16 bytes), then seven pairs
uint32_t g_photo_widget = 0;  // the prompt widget last given the photo pairs
bool g_has_export = false;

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

template <typename... Args>
uint32_t CallAt(uint32_t address, Args... args) {
    auto* rt = REX_RUNTIME();
    PPCFunc* fn = rt ? rt->FindFunction(address).value_or(nullptr) : nullptr;
    return fn ? larecomp::guest::Call<uint32_t>(fn, static_cast<uint32_t>(args)...) : 0;
}

void ShowNotice(uint8_t* base, const std::string& text) {
    static uint32_t name = 0;
    if (!name) {
        auto* memory = larecomp::guest::AddressSpace();
        name = memory ? memory->SystemHeapAlloc(32, 16) : 0;
        if (!name) return;
        std::snprintf(reinterpret_cast<char*>(base + name), 32, "%s", kNoticeState);
    }
    mcla_menu::SetGameText(kNoticeTitleKey, TextFor(base).button);
    mcla_menu::SetGameText(kNoticeTextKey, text.substr(0, 127).c_str());

    const uint32_t ui = ReadGuestU32(base, kUiManagerPtr);
    const uint32_t nav = ui ? ReadGuestU32(base, ui + 52) : 0;
    const uint32_t state = nav ? CallAt(kFindStateFn, nav + 4, name) : 0;
    if (!state) {
        LARECOMP_APP_WARN("[photo-still] no message box to show \"{}\" in", text);
        return;
    }
    const uint32_t vtable = ReadGuestU32(base, state);
    CallAt(ReadGuestU32(base, vtable + kStateActivate), state);
    CallAt(ReadGuestU32(base, vtable + kStateFocus), state, 1u);
    CallAt(ReadGuestU32(base, vtable + kStateShow), state, 1u);
}

// The folder and the file on a line each, the folder by its last two names
// ("Pictures\LARecomp"): the whole path does not fit the box.
std::string Where(const std::string& path_utf8) {
    const fs::path path(std::u8string(path_utf8.begin(), path_utf8.end()));
    const fs::path dir = path.parent_path();
    const std::u8string shown = (dir.parent_path().filename() / dir.filename()).u8string();
    const std::u8string file = path.filename().u8string();
    return std::string(shown.begin(), shown.end()) + "\r" + std::string(file.begin(), file.end());
}

void Finish(const uint8_t* base, const std::string& saved_path) {
    HideUi(false);
    const LangText& text = TextFor(base);
    if (saved_path.empty())
        g_notice = text.failed;
    else
        g_notice = std::string(text.saved) + "\r" + Where(saved_path);
    g_phase = Phase::kIdle;
}

bool UpdateCameraPrompt(uint8_t* base, bool photo) {
    const uint32_t icon = larecomp::keyboard::PhotoCameraIcon(base, photo);
    if (!photo || !g_guest) return false;
    const uint32_t address = g_guest + 16 + 8 * larecomp::prompts::PhotoRotatePairIndex(g_has_export);
    const uint32_t wheel = larecomp::keyboard::PhotoZoomIcon();
    const uint32_t zoom = wheel ? wheel : ReadGuestU32(base, kPhotoPrompts + 8 * 4);
    const uint32_t hand = larecomp::keyboard::PhotoPanIcon();
    const uint32_t pan = hand ? hand : ReadGuestU32(base, kPhotoPrompts + 8 * 5);
    bool changed = false;
    if (ReadGuestU32(base, address) != icon) { WriteGuestU32(base, address, icon); changed = true; }
    if (ReadGuestU32(base, address + 8) != zoom) { WriteGuestU32(base, address + 8, zoom); changed = true; }
    if (ReadGuestU32(base, address + 16) != pan) { WriteGuestU32(base, address + 16, pan); changed = true; }
    return changed;
}

}  // namespace

void PhotoStillPrompts(PPCContext& ctx, uint8_t* base) {
    if (ctx.r4.u32 != kPhotoPrompts || ctx.r5.u32 != kPhotoPromptCount) return;
    g_photo_widget = ctx.r3.u32;
    if (!g_guest) {
        auto* memory = larecomp::guest::AddressSpace();
        g_guest = memory ? memory->SystemHeapAlloc(16 + 8 * (kPhotoPromptCount + 1), 16) : 0;
        if (!g_guest) return;
    }
    const uint32_t key = g_guest;
    const uint32_t pairs = g_guest + 16;
    constexpr char kKey[16] = "LAR_PHOTO_EXP";
    std::memcpy(base + key, kKey, sizeof(kKey));

    g_has_export = Available();
    // Every time: a language switch rebuilds the table.
    const PPCContext saved = ctx;
    if (g_has_export) mcla_menu::SetGameText(kKey, TextFor(base).button);
    ctx = saved;

    // The export entry goes second: left of SNAP PHOTO.
    if (g_has_export) {
        std::memcpy(base + pairs, base + kPhotoPrompts, 8);
        WriteGuestU32(base, pairs + 8, kIconX);
        WriteGuestU32(base, pairs + 12, key);
        std::memcpy(base + pairs + 16, base + kPhotoPrompts + 8, 8 * (kPhotoPromptCount - 1));
    } else {
        std::memcpy(base + pairs, base + kPhotoPrompts, 8 * kPhotoPromptCount);
    }
    UpdateCameraPrompt(base, true);
    ctx.r4.u64 = pairs;
    ctx.r5.u64 = kPhotoPromptCount + (g_has_export ? 1 : 0);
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
    const bool photo = PhotoSnapShotInFront(base);
    if (!PhotoSnapShotActive(base)) g_photo_widget = 0;
    if (UpdateCameraPrompt(base, photo) && photo && g_photo_widget) {
        const PPCContext saved = ctx;
        ctx.r3.u64 = g_photo_widget;
        ctx.r4.u64 = g_guest + 16;
        ctx.r5.u64 = kPhotoPromptCount + (g_has_export ? 1 : 0);
        __imp__rex_sub_8262FFE0(ctx, base);
        ctx = saved;
    }
    if (!g_notice.empty()) {
        const std::string text = std::move(g_notice);
        g_notice.clear();
        const PPCContext saved = ctx;
        ShowNotice(base, text);
        ctx = saved;
    }
    switch (g_phase) {
        case Phase::kIdle:
            return;
        case Phase::kSettling: {
            if (--g_settle > 0) return;
            mc::cinematic::StillRequest request;
            request.id = ++g_still_id;
            request.path = NewPhotoPath();
            if (mc::ultrawide::Active()) request.aspect = mc::ultrawide::DisplayAspect();
            std::string why = "the export folder cannot be used";
            if (request.path.empty() || !mc::cinematic::CaptureStillRequest(request, &why)) {
                LARECOMP_APP_WARN("[photo-still] not exported: {}", why);
                Finish(base, {});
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
                Finish(base, result.ok ? result.path : std::string());
            } else if (std::chrono::steady_clock::now() - g_since > kCaptureTimeout) {
                LARECOMP_APP_WARN("[photo-still] not exported: the capture never finished");
                Finish(base, {});
            }
            return;
        }
    }
}

// Adds the export's message box to the photo album's dialogs.
bool AmendPhotoDialog(std::string& text) {
    const size_t at = text.rfind("</scxml>");
    if (at == std::string::npos) return false;
    const std::string box =
        std::string("   <state id=\"") + kNoticeState + "\" class=\"UIMessageBox\">"
        "\r\n      <transition event=\"uinput.cancel_pressed\"></transition>"
        "\r\n      <data name=\"title\" expr=\"" + kNoticeTitleKey + "\"></data>"
        "\r\n      <data name=\"description\" expr=\"" + kNoticeTextKey + "\"></data>"
        "\r\n      <state id=\"" + kNoticeState + "_Ok\" desc=\"Common_Ok\" class=\"UIComponent\">"
        "\r\n         <transition event=\"uinput.action_pressed\">"
        "\r\n            <action expr=\"game.playSound('UI_MENU_SELECT')\"></action>"
        "\r\n            <action expr=\"UI.DeactivateAndUnfocus(" + kNoticeState + ")\"></action>"
        "\r\n         </transition>\r\n      </state>\r\n   </state>\r\n\r\n";
    text.insert(at, box);
    return true;
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>
#include <string>
#include "hooks_internal.h"

void PhotoStillPrompts(PPCContext&, uint8_t*) {}
void PhotoStillOnEvent(PPCContext&, uint8_t*) {}
void PhotoStillTick(PPCContext&, uint8_t*) {}
bool AmendPhotoDialog(std::string&) { return false; }
#endif  // REXGLUE_HAS_XEO3_TARGET

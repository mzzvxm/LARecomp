#pragma once
//
// Shared by the hook files in this folder and nothing else; hooks.h is the
// public side. All of it was file-local while every hook lived in one
// hooks.cpp: the big-endian guest accessors, the guest clock fields, and the
// functions one category calls from another -- mostly InitHooks() and
// Patch_DeltaTimePre() in hooks.cpp calling into the rest.
//

#include "../../guest_words.h"
#include "../input/camera_prompt_core.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

// Guest memory is big-endian; these read and write it straight off the membase.
inline uint32_t ReadGuestU32(const uint8_t* base, uint32_t addr) {
    return larecomp::be::Load32(base + addr);
}

struct GuestMenuView {
    bool paused = false;
    bool photo = false;
};

inline GuestMenuView ReadGuestMenuView(const uint8_t* base) {
    if (!base) return {};
    const uint32_t pause = ReadGuestU32(base, 0x828CCEA0u);  // Game_IsPaused
    const uint32_t hud = ReadGuestU32(base, 0x8286D8D4u);    // photo-mode byte read by sub_822C0320
    return {pause >= 0x10000u && pause < 0xE0000000u && base[pause + 4] != 0 && base[pause + 10] == 0,
            hud >= 0x10000u && hud < 0xE0000000u && base[hud + 0x51380u] != 0};
}

inline void WriteGuestU32(uint8_t* base, uint32_t addr, uint32_t val) {
    larecomp::be::Store32(base + addr, val);
}

inline float ReadGuestF32(const uint8_t* base, uint32_t addr) {
    uint32_t be = larecomp::be::Load32(base + addr);
    float val;
    std::memcpy(&val, &be, sizeof(float));
    return val;
}

inline void WriteGuestF32(uint8_t* base, uint32_t addr, float val) {
    uint32_t be;
    std::memcpy(&be, &val, sizeof(float));
    larecomp::be::Store32(base + addr, be);
}

// The guest timer object is at 0x827D7500, so its struct offsets map onto
// absolute addresses. [r3+8] is the published frame delta, already used by the
// camera and chassis hooks.
constexpr uint32_t kGuestFrameDelta  = 0x827D7508;  // [r3+8]
constexpr uint32_t kGuestFrameRate   = 0x827D750C;  // [r3+12]
constexpr uint32_t kGuestAccumA      = 0x827D7514;  // [r3+20]
constexpr uint32_t kGuestAccumB      = 0x827D7518;  // [r3+24]
constexpr uint32_t kGuestTimeScale   = 0x827D7554;  // [r3+84]
// The guest's OWN delta clamp, applied by the fsel pairs at 0x821BDC78 and
// 0x821BDC88 at the end of sub_821BDA90: [r3+40] is a floor and [r3+36] a
// ceiling on both [r3+8] and [r3+88]. An engine_dt pinned to exactly the
// ceiling means real frames are at or past it - a symptom of slow frames, not
// a cause. Logged so that is visible rather than inferred.
constexpr uint32_t kGuestDtMax      = 0x827D7524;  // [r3+36]
constexpr uint32_t kGuestDtMin      = 0x827D7528;  // [r3+40]

// graphics.cpp
void ApplyAspectRatioPatch();

// readback_window.cpp
// Who is holding the global resolve readback (d3d12_/vulkan_readback_resolve) open.
enum class ReadbackClient : uint8_t { kVinyl, kPhoto, kCount };
// Keeps the resolve readback on for at least `hold_ns` from now on behalf of
// `client`. Leaves it alone if the user turned it on themselves.
void HoldGlobalReadback(ReadbackClient client, int64_t hold_ns);
// Per frame: turns it back off once every client's hold has run out, if it was
// HoldGlobalReadback that turned it on.
void TickGlobalReadback();

// photo_album.cpp
// From TakePicture until the grab is done (snapshot vhsm phase 6 or 3).
bool PhotoCaptureInProgress(const uint8_t* base);

// ui.cpp
// True while the startup legal/logo movie is still playing before the 3D title
// screen's render passes are enabled (dword_82830B14 != 0 && legals+14 == 0).
bool IntroScreenActive();
// A tenth of a second from photoAlbum.EnableCity: the city draws again while the
// album movie still shows the full-screen photo.
bool PhotoCityReturning();
// photo_ui_trace is on and the photo album scene is up.
bool PhotoUiTracing(const uint8_t* base);

// photo_export.cpp (photo_album_export): called with every "photoAlbum" command, before
// the game's handler. Keeps the EXPORT ALBUM texts in the string table; for UploadPhoto
// it writes the album to disk and returns true -- the game's handler must not run then.
// May call guest code through ctx.
struct PPCContext;
bool PhotoAlbumExportCommand(PPCContext& ctx, uint8_t* base, uint32_t cmd);

// vehicle_sort.cpp: Y in the garage's manage-ride list. Every statechart event of
// channel 0, before the game's dispatch. May call guest code through ctx.
void VehicleSortOnEvent(PPCContext& ctx, uint8_t* base);
void VehicleSortTick(PPCContext& ctx, uint8_t* base);

// EXPORT PHOTO in photo mode (photo_still.cpp).
void PhotoStillPrompts(PPCContext& ctx, uint8_t* base);  // before the prompt widget (sub_8262FFE0)
// taillight_color.cpp: Y on the paint shop's closed TAILLIGHTS row, in the footer.
void TaillightPromptBegin(PPCContext& ctx);
void TaillightPromptEnd();
void TaillightPrompts(PPCContext& ctx, uint8_t* base);
void PhotoStillOnEvent(PPCContext& ctx, uint8_t* base);  // statechart dispatch, channel 0
void PhotoStillTick(PPCContext& ctx, uint8_t* base);     // once a frame
bool PhotoSnapShotInFront(const uint8_t* base);          // photo_album.cpp
bool PhotoSnapShotActive(const uint8_t* base);           // photo_album.cpp
bool GarageSpinInFront(const uint8_t* base);             // photo_album.cpp
larecomp::prompts::VinylPage VinylPageInFront(const uint8_t* base);  // photo_album.cpp
bool ReplayViewerInFront(const uint8_t* base);  // photo_album.cpp
std::string PhotoExportDirUtf8();                        // photo_export.cpp
// The folder as the game's boxes name it ("Pictures/LARecomp").
std::string PhotoExportShownDirUtf8(const std::string& folder_utf8);
// vinyl.cpp: the export's name window and message box.
void VinylExportTick(uint8_t* base);

// rear_view.cpp: the game's HUD form. 1 shown, 0 hidden, -1 while there is none.
int GuestHudShown(const uint8_t* base);
void HideGuestHud(uint8_t* base);  // race_camera_test

// ui_smooth.cpp (ui_interpolate): what ui.cpp's movie pacing tells the interpolation.
// A paced movie came up for a step in this update, stepped or held back.
void UiSmoothTouch(uint32_t context, int64_t now_ns);
// The movie is about to take a step; it belongs on its schedule at step_ns and the
// steps are period_ns apart.
void UiSmoothNoteStep(uint32_t context, int64_t step_ns, int64_t period_ns);

// vinyl.cpp
void ApplyVinylLayerCaps();
void TickVinylReadbackWindow();
// The rows the garage's vinyl screens gain, in the menu's XML.
bool AmendVinylMenu(std::string& text, std::string* missing = nullptr);
bool AmendGamerList(std::string& text, std::string* missing = nullptr);    // gamer_list_button.cpp: VOTE TO KICK on the online player list
bool AmendPhotoDialog(std::string& text, std::string* missing = nullptr);  // photo_still.cpp: EXPORT PHOTO's message box
bool AmendPaintMenu(std::string& text, std::string* missing = nullptr);    // taillight_color.cpp: the paint shop's TAILLIGHTS row
bool AmendCarbonMenu(std::string& text, std::string* missing = nullptr);   // carbon_parts.cpp: the paint shop's CARBON FIBER submenu
// carbon_parts.cpp: a garage.SetMiscColor id of that submenu; false for any other id.
bool CarbonMenuCommand(uint8_t* base, uint32_t id, uint32_t config, uint32_t entity);

// vinyl_shapes.cpp
void DumpVinylShapes();
void RequestVinylShapeCapture();
void TickVinylShapeCapture();

// dev_options.cpp
void ApplyDebugOptions();
void ApplyPerfDebugOptions();
void ApplyLoadTimeDevOptions();

// render_phases.cpp
extern std::atomic<uint64_t> g_frame_heartbeat;  // bumped by Patch_DeltaTimePre
extern std::atomic<uint32_t> g_frame_thread_id;  // the operating system's id of the thread that bumps it
void TickPlantedFrameStall();  // mcla_stall_frame_seconds (debug): parks the frame thread once, about 10 s after the first frame
void ApplyRenderPhaseMask();
void LogRenderPhaseMaskOnce();
void StartFreezeWatchdog();

// rear_view.cpp
void TickRearView();
void BeginMirrorTraffic(bool enabled);

// road_reflection_cars_test.cpp: mcla_gpu_road_reflection_cars_test (debug): the log of a change and the 600-frame counts.
void TickRoadReflCars();

// stick_deadzone.cpp: state = the guest's X_INPUT_STATE, just read from the SDK.
void ApplyStickDeadzones(uint8_t* base, uint32_t state);

// vibration.cpp
void TickVibration();
// The two motor speeds the drivers were last told to run for `user` (left in the high half; 0 with the option
// off or the window in the background). Any thread.
uint32_t VibrationDriven(uint32_t user);
// How often the window has come back to the front (vibration.cpp). Any thread.
uint32_t VibrationReturns();

// world_tuning.cpp
void ApplyAmbientDensityTuning();
void ApplyFragTuneOverrides();

// traffic_probe.cpp: mcla_traffic_probe / mcla_traffic_probe_spawn (debug): the log of the ambient cars, the pools and the police, and the one-call
// spawn test. TickTrafficProbe runs once a frame (Patch_DeltaTimePre); TrafficProbeNoteItem is called at the entry of the traffic item draw
// (traffic_shadow.cpp's Patch_AmbientCascadeDraw, r3 = the item) and only reads.
void TickTrafficProbe();
void TrafficProbeNoteItem(uint32_t item);

// rubberband.cpp
void ApplyRubberBandLevel();
void SetRubberBandLevelOption(int level);  // dev_options.cpp
void ApplyDifficultyPreset(); // difficulty_preset: the Complete Edition's or the launch build's tune table
void ApplyRubberBandScales();
void ApplyRubberBandLive();   // copies the scaled tune into the AI racers mid-race
void DumpRubberBandTuning();

// frame_timing.cpp: the spin counters the timing log reports.
extern std::atomic<uint64_t> g_fence_hook_calls;
extern std::atomic<uint64_t> g_fence_switches;
extern std::atomic<uint64_t> g_fence_switch_us;
extern std::atomic<uint64_t> g_limiter_spin_us;
extern std::atomic<uint64_t> g_limiter_spins;

// frame_pacing.cpp
namespace mc::pacing {
// MCLAFrameDelta, inside the game clock's update: the planned step, in guest
// timebase ticks, replaces the measured one. False outside the game clock's
// call or when frame_pacing is not planning.
bool TakePlannedTicks(uint64_t& ticks);
// Frames are being planned: the renderer holds them to their times, which also
// keeps the FPS LIMIT, so the frame limiter stands down.
bool Active();
// Patch_60FPS_Byte, at every guest swap: gives the renderer the time of the
// frame the game handed over, if this swap is that frame's.
void OnGuestSwap();
// cam_trace: the plan of the update in progress (QPC) and the latency L (ms).
void TraceState(int64_t& target, double& latency_ms);
// F3 reads the latest published plan from the UI thread.
bool ReadPerformancePlan(double& latency_ms, double& step_ms);
}  // namespace mc::pacing

// timing_log.cpp
bool TimingLogEnabled();
void RecordFrameTime();
extern std::atomic<int32_t> g_substep_last;
extern std::atomic<uint64_t> g_fixedstep_hits;

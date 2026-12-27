// Frame pacing: every frame stays on screen for exactly the time step the game
// simulated it with.
//
// Why the camera jumped above 30 FPS (cam_trace, fps_limit 120, driving: about
// 95 FPS, frame times from 7.5 to 19 ms and more):
//
// The game's frame (default.xex):
//   sub_82131508, the main loop: sub_822C1FA8 updates the game -- the clock
//     (sub_821BDA90 on the game clock 0x827D7500), the physics in substeps of the
//     clock's step, the cameras -- then sub_82305D00 hands the frame over: it
//     waits for the render thread to finish the frame it was given last
//     (sub_823057E8, "render done"), swaps the frame buffers (sub_82305B38) and
//     signals the render thread to draw the update that just ran.
//   sub_82305E38, "[MC] Render Thread": waits for the hand-over, draws, ends with
//     D3DDevice_Swap, signals render done.
// So update k+1 runs while the render thread draws frame k.
//
// The time step of update k is the time between the clock reads that start
// updates k-1 and k (MCLAFrameDelta). When the game does not hold the FPS LIMIT
// -- the update itself is the slowest part -- frame k is swapped right after
// update k+1 starts, plus the render thread's time: it is on screen for about as
// long as update k took, but was simulated with the time update k-1 took.
// Driving, consecutive frame times differ by several ms, so the world moved by
// the wrong amount for the time each frame was shown, back and forth: the camera
// "jumping". Measured: 67-71% of frames within 1 ms of their step, 8-12 errors
// over 2 ms a second, 2.5 ms rms; at 70 m/s a 5 ms error is 35 cm.
//
// The pacer plans, when an update starts, the time its frame reaches the screen,
//
//     T(k) = max(T(k-1) + the FPS LIMIT period, now + L),
//
// has the update simulate exactly T(k) - T(k-1), and the Plume renderer presents
// the frame at T(k) (gpu.h SetNextPresentTarget). The renderer submits the
// GPU work first and defers the present to its deadline so it can record the
// next frame meanwhile. L is the planned latency from an update's start to
// its frame on screen. It follows readiness feedback and the presentation's
// frame statistics. Waiting for the previous deadline is kept out of readiness
// feedback so the hold cannot inflate L.
//
// Measured with cam_trace, the frame's time on screen against its step:
//   free-fly camera at 70 m/s, FPS LIMIT 120 held: within 1 ms 77% -> 98-99%,
//     errors over 2 ms 12.6/s -> 0.4-1/s, camera position error p99 51 -> 2-11 cm.
//   the same at FPS LIMIT 240, not reached (~130 FPS): 86-88% -> 97-99%,
//     6-9/s -> 0.6-1.8/s.
//   driving at FPS LIMIT 120, not reached (~95 FPS): 64-67% -> 97%, 14-15/s -> 1-2/s.
// The frame rate stayed within the run-to-run spread (+-5 FPS). Online sessions
// keep the game's own ten-frame average of the step (sub_822C1FA8 when
// sub_82387A18 is set), so there the step is the average of the planned ones.
//
// The plan travels with the game's own hand-over: the update that just ran is the
// one the render thread draws next, and sub_82305B38 runs between the render-done
// wait and the signal, while the render thread is idle -- so T(k) is handed over
// there and read back at that frame's swap (Patch_60FPS_Byte, frame_timing.cpp).

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/chrono.h>
#include "settings/larecomp_settings.h"
#include <rex/ppc/recompiled_code.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

#include "crash_handler.h"
#include "hooks.h"
#include "frame_limit.h"
#include "hooks_internal.h"
#include "mc_engine/cinematic/scenery_phase.h"
#include "guest_timing.h"
#include "frame_pacing_rules.h"
#include "state_watch.h"
#include "traffic_step.h"
#include "traffic_trace.h"
#include "mc_engine/camera/camera_trace.h"
#include "../cinematic/capture_mode.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/input/steering_trace.h"
#include "mc_engine/input/keyboard_steering_policy.h"
#include "gpu/performance_card.h"

#if defined(LARECOMP_HAS_GPU)
#include "gpu/gpu.h"
#include "gpu/scene_noise.h"
#include "gpu/latency.h"
#include "gpu/present_schedule.h"
#include "gpu/menu_world.h"
#include "gpu/view_context.h"
#include "mc_engine/keyboard_native.h"
#include "mc_engine/online/system_link.h"
#endif


REX_EXTERN(__imp__rex_sub_821BDA90);  // clock update (vtable slot 2 of the clock objects)
REX_EXTERN(__imp__rex_sub_82305B38);  // the hand-over's frame-buffer swap

namespace {

constexpr uint32_t kGameClock = 0x827D7500;
// The game's input recorder; the bit of its mode byte that says a replay is playing.
constexpr uint32_t kRecorderPtr = 0x828CCFC4, kRecorderMode = 76;
constexpr uint8_t kPlaying = 0x40;

namespace rules = mc::pacing::rules;

int64_t Qpc() {
#if defined(_WIN32)
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
#else
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

double QpcPerMs() {
#if defined(_WIN32)
    static const double per_ms = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart) / 1000.0;
    }();
    return per_ms;
#else
    return 1000000.0;
#endif
}

bool Wanted() {
#if defined(LARECOMP_HAS_GPU)
    // Capture mode: a fixed step sets the time step itself; nothing waits for a planned time.
    return rules::Wanted(larecomp::settings::frame_pacing.Get() != 0,
                         larecomp::settings::real_frame_delta.Get(), mc::cinematic::FixedStepActive(),
                         mcla::gpu::SchedulesPresents(), mcla::gpu::latency::XellPacedUpdate());
#else
    return false;
#endif
}

// Update thread.
rules::Plan g_plan;
// The clock read being planned: its step in guest timebase ticks, for MCLAFrameDelta.
thread_local bool t_game_clock = false;
bool g_have_step = false;
uint64_t g_step_ticks = 0;
// T of the update in progress, and whether its hand-over is still to come.
int64_t g_update_target = 0;
bool g_update_planned = false;
#if defined(LARECOMP_HAS_GPU)
rules::FrameTarget<mcla::gpu::PresentTarget> g_frame_target;
#endif
std::atomic<bool> g_active{false};
std::atomic<uint64_t> g_performance_plan{0};

// The renderer reports when work was ready and how far the screen missed the hold.
void FeedReports([[maybe_unused]] double ms) {
#if defined(LARECOMP_HAS_GPU)
    mcla::gpu::PresentReport reports[64];
    const uint32_t n = mcla::gpu::TakePresentReports(reports, 64);
    for (uint32_t i = 0; i < n; ++i) {
        const auto& report = reports[i];
        if (report.on_screen) {
            rules::NoteShown(g_plan, report.planned, static_cast<double>(report.late) / ms,
                             static_cast<double>(report.behind) / ms, ms,
                             !larecomp::settings::frame_pacing_carry_missed_refresh.Get());
        } else if (const int64_t start = rules::StartOf(g_plan, report.target)) {
            if (report.late > 0) rules::NoteNotReady(g_plan);
            rules::NoteReady(g_plan, static_cast<double>(report.target + report.late - start) / ms);
        }
    }
#endif
}

// One line every half minute: what the plan settled on.
void LogPlan(int64_t now) {
    const double ms = QpcPerMs();
    if (g_plan.last_log != 0 && static_cast<double>(now - g_plan.last_log) < 30000.0 * ms) return;
    if (g_plan.last_log != 0) {
        MC_INFO("[pacing] latency {:.1f} ms (frames need {:.1f}, bound {:.1f}), step {:.2f} ms, GPU "
                "past the hold {:.2f} ms, {} latency samples, {} reanchors",
                g_plan.latency / ms, g_plan.need_ms, g_plan.bound_ms, g_plan.step / ms,
                g_plan.gpu_late_ms, g_plan.sample_count, g_plan.reanchors);
        g_plan.reanchors = 0;
    }
    g_plan.last_log = now;
}

// Plans the update about to start at `now`; returns `now`.
int64_t PlanFrame(int64_t now) {
    g_have_step = false;
    if (!Wanted()) {
        g_plan = {};
        g_update_target = 0;
        g_update_planned = false;
        g_active.store(false, std::memory_order_relaxed);
        return now;
    }
    const double ms = QpcPerMs();
#if defined(LARECOMP_HAS_GPU)
    const uint32_t refresh_hz = mcla::gpu::PacingRefreshMode();
    const int64_t refresh = mcla::gpu::PacingRefreshPeriod(now);
    const int64_t phase = mcla::gpu::PacingRefreshPhase(now);
#else
    const int64_t refresh = 0, phase = 0;
    const uint32_t refresh_hz = 0;
#endif
    const int64_t step = rules::Update(g_plan, now, ms, [&] { FeedReports(ms); }, [&] {
        LogPlan(now);
        if (const double replay = mc::pacing::ReplayStep(); replay > 0.0) {
            return static_cast<int64_t>(mc::pacing::UpdatePeriodUs(replay, 0) * ms / 1000.0);
        }
        int32_t limit = mc::pacing::FpsLimit();
#if defined(LARECOMP_HAS_GPU)
#if defined(__APPLE__)
        auto generation = mcla::gpu::FrameGenerationFpsLimit;
        auto dlss = mcla::gpu::DlssFrameGenerationFpsLimit;
        auto automatic = [](int32_t, int32_t other) {
            return mcla::gpu::MetalFxAutoFpsLimit(other);
        };
#else
        auto generation = [](int32_t value) { return value; };
        auto dlss = generation;
        auto automatic = [](int32_t, int32_t other) { return other; };
#endif
        limit = mc::pacing::PresentFrameLimit(limit, mc::pacing::FpsLimitOverride() >= 0,
            generation, dlss, automatic, mcla::gpu::LimitFrameRateForComposedPresents);
#endif
        // No limit: at least a millisecond apart.
        return static_cast<int64_t>(limit > 0 ? 1000.0 * ms / limit : ms);
    }, refresh, phase, refresh_hz);
    if (step > 0) {
        // Into guest timebase ticks; MCLAFrameDelta's hitch clamp still applies.
        const double hz = static_cast<double>(rex::Clock::GetGuestTickFrequency());
        g_step_ticks = static_cast<uint64_t>(static_cast<double>(step) / ms * 0.001 * hz + 0.5);
        g_have_step = g_step_ticks > 0;
    }
    g_update_target = g_plan.target;
    g_update_planned = true;
    if (mcla::performance::ActiveSession()) {
        const auto latency_us = static_cast<uint32_t>(1000.0 * g_plan.latency / ms + 0.5);
        const auto step_us = static_cast<uint32_t>(1000.0 * g_plan.step / ms + 0.5);
        g_performance_plan.store(uint64_t(latency_us) << 32 | step_us, std::memory_order_relaxed);
    }
    g_active.store(true, std::memory_order_relaxed);
    return now;
}

}  // namespace

namespace mc::pacing {

bool TakePlannedTicks(uint64_t& ticks) {
    if (!t_game_clock || !g_have_step || !Active()) return false;
    ticks = g_step_ticks;
    return true;
}

bool Active() {
#if defined(LARECOMP_HAS_GPU)
    if (mcla::gpu::latency::XellBlocksSchedule()) return false;
#endif
    return g_active.load(std::memory_order_relaxed);
}

void OnGuestSwap() {
#if defined(LARECOMP_HAS_GPU)
    // Taken even when unused, so that it cannot reach a later frame.
    const auto target = g_frame_target.TakeAtSwap();
    if (!Active() || mcla::gpu::latency::XellPacedHandOver()) return;
    mcla::gpu::SetNextPresentTarget(target);
#endif
}

void TraceState(int64_t& target, double& latency_ms) {
    target = g_update_target;
    latency_ms = g_plan.latency / QpcPerMs();
}

bool ReadPerformancePlan(double& latency_ms, double& step_ms) {
    const uint64_t plan = g_performance_plan.load(std::memory_order_relaxed);
    if (!Active() || plan == 0) return false;
    latency_ms = double(plan >> 32) / 1000.0;
    step_ms = double(uint32_t(plan)) / 1000.0;
    return true;
}

}  // namespace mc::pacing

// The clock update. The game clock's call is the start of a game update: it is
// planned here, before the original reads the timebase, and MCLAFrameDelta takes
// the planned step from inside it.
extern "C" REX_FUNC(rex_sub_821BDA90) {
    if (ctx.r3.u32 != kGameClock) {
        __imp__rex_sub_821BDA90(ctx, base);
        return;
    }
    // Before anything paces this update: f1 is the step a replay recorded for it.
    const uint32_t recorder = ReadGuestU32(base, kRecorderPtr);
    const bool playing = recorder && (base[recorder + kRecorderMode] & kPlaying);
    mc::pacing::g_replay_step.store(mc::pacing::ReplayStepFrom(playing, ctx.f1.f64), std::memory_order_relaxed);
    mc::traffic_trace::Jitter();
    const int64_t now = PlanFrame(Qpc());
    mc::camtrace::NoteGameClock(now);
    mc::state_watch::PollLocalCar(base, ctx.r13.u32);
    t_game_clock = true;
    __imp__rex_sub_821BDA90(ctx, base);
    t_game_clock = false;
}

REX_EXTERN(__imp__rex_sub_822C1FA8);
extern "C" REX_FUNC(rex_sub_822C1FA8) {
    if (CrashTestGuestAbortDue()) {
        // mcla_test_crash=abort-guest: the game's own bad indirect call, made on the main guest thread.
        ctx.last_indirect_target = 0xCDCDCDCD;
        rex::ppc::ResolveFunction(0xCDCDCDCD)(ctx, base);
    }
    const bool trace = mc::steering_trace::gate.Enabled();
    larecomp::keyboard_steering::frame_source.Begin();
    if (trace) mc::steering_trace::Begin();
    mc::guest_timing::EnterUpdate();
    __imp__rex_sub_822C1FA8(ctx, base);
    mc::guest_timing::EndUpdate();
    if (trace) mc::steering_trace::End(base);
    larecomp::keyboard_steering::frame_source.End();
}

// The hand-over's frame-buffer swap: the render thread is idle and draws the
// update that just ran next.
extern "C" REX_FUNC(rex_sub_82305B38) {
#if defined(LARECOMP_HAS_GPU)
    g_frame_target.HandOver(std::exchange(g_update_planned, false)
                                ? mcla::gpu::PresentTarget{
                                      g_update_target,
                                      rules::DropsCarry(g_plan, larecomp::settings::frame_pacing_carry_missed_refresh.Get())}
                                : mcla::gpu::PresentTarget{});
#endif
    mc::camtrace::OnHandOver();
    mc::cinematic::scenery::OnHandOver();
    // Capture mode: the frame is stamped with the update that just ran, and whether it belongs to the take, here, where the render thread is
    // idle: the swap that follows takes the stamp, so a frame's identity cannot be late or early whatever the threads do.
    mc::cinematic::CaptureOnHandOver();
#if defined(LARECOMP_HAS_GPU)
    constexpr uint32_t kUnscaledStep = 0x827D7558;  // timer + 0x58: the frame's delta before the time scale
    mcla::gpu::view_context::OnHandOver({SystemLinkSessionUp(), larecomp::keyboard::CurrentMenuState(), mcla::gpu::menu_world::GarageLighting(),
                                         false, ReadGuestF32(base, kUnscaledStep)});
    // A running scene's repeatable noise (gpu/scene_noise.h): the frame is tagged with the scene update that just ran, here, for the same reason: the swap that
    // follows is too late (the renderer opens the frame's list at its first draw) and counting the renderer's lists drifts (idle presents, flushes).
    mcla::gpu::scene_noise::OnHandOver();
    mcla::gpu::latency::XellHandOver();
#endif
    __imp__rex_sub_82305B38(ctx, base);
    mc::traffic_step::OnHandOver(base);
    mc::traffic_trace::OnHandOver(base, ctx.r13.u32);
}

#else  // REXGLUE_HAS_XEO3_TARGET

#include <cstdint>

namespace mc::pacing {
bool TakePlannedTicks(uint64_t&) { return false; }
bool Active() { return false; }
bool ReadPerformancePlan(double&, double&) { return false; }
void OnGuestSwap() {}
void TraceState(int64_t& target, double& latency_ms) {
    target = 0;
    latency_ms = 0;
}
}  // namespace mc::pacing

#endif  // REXGLUE_HAS_XEO3_TARGET

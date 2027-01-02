#ifndef REXGLUE_HAS_XEO3_TARGET
#include "steering_trace.h"
#include "pad_response.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <format>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include "larecomp_log.h"
#include "spdlog_console.h"
#include "larecomp_guest.h"
#include "mc_engine/cinematic/state_log_core.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/input/mouse_look.h"
#include "mc_engine/online/race_rules.h"

namespace mc::steering_trace {
Gate gate;
namespace {
using Clock = std::chrono::steady_clock;
using mc::cinematic::statelog::LogWriter;
struct Row {
    bool control = false, ramp = false, encoded = false, vehicle = false, lx_valid = false, control_finished = false, accumulator_valid = false;
    uint32_t control_ptr = 0, vehicle_ptr = 0, index = 0, valid = 0, flags = 0, flags2 = 0;
    int lx = 0, branch = 0, byte = 0;
    float before = 0, target = 0, rate = 0, ramp_result = 0, pre = 0, decoded = 0, after = 0, veh = 0, accumulator = 0;
};
thread_local Row row;
thread_local bool in_update = false;
thread_local bool selected_ramp = false;
std::unique_ptr<LogWriter> writer;
Summary summary;
uint64_t tick = 0;
Clock::time_point since;
bool last_setting = false;
constexpr uint32_t kClock = 0x827D7500;
}

void Configure(bool on) {
    if (on == last_setting) return;
    last_setting = on;
    gate.enabled.store(false, std::memory_order_release);
    in_update = false;
    if (writer && writer->IsOpen()) {
        LARECOMP_APP_INFO("[steering-trace] closing: {} updates, {} dropped", tick, writer->dropped());
        writer->Close(tick);
    }
    if (!on) return;
    const auto path = mc::cinematic::statelog::FirstFreePath(
        (LarecompLogFolder() / "steering-trace.csv").string(), [](const std::string& p) {
            std::error_code ec; return std::filesystem::exists(std::filesystem::path(std::u8string(p.begin(), p.end())), ec);
        });
    if (!writer) writer = std::make_unique<LogWriter>();
    if (!writer->Open(path, "update,monotonic_us,lx_valid,lx,control,index,valid,clock88,clock8,ramp,branch,rate,target,before,ramp_result,encoded,pre,byte,decoded,control_after,vehicle,vehicle_steer,flags,flags2,accumulator_valid,accumulator\n")) {
        LARECOMP_APP_ERROR("[steering-trace] cannot open {}", path); return;
    }
    summary = {}; tick = 0; since = Clock::now();
    gate.enabled.store(true, std::memory_order_release);
    LARECOMP_APP_INFO("[steering-trace] open: {}", path);
}
void Begin() { row = {}; selected_ramp = false; in_update = true; }
void Pad(int16_t lx) { if (in_update) { row.lx = lx; row.lx_valid = true; } }
void ControlBegin(uint8_t* base, uint32_t control) {
    if (!in_update || !base || !control) return;
    const uint32_t index = ReadGuestU32(base, control + 96);
    if (row.control && (row.index == 0 || index != 0)) return;
    const int lx = row.lx; const bool lx_valid = row.lx_valid;
    row = {}; row.lx = lx; row.lx_valid = lx_valid;
    row.control = true; row.control_ptr = control; row.index = index;
    row.vehicle_ptr = ReadGuestU32(base, control + 52);
}
void ControlEnd(uint8_t* base, uint32_t control) {
    if (!in_update || !row.control || control != row.control_ptr) return;
    row.valid = base[control + 140]; row.after = ReadGuestF32(base, control + 24); row.control_finished = true;
}
void RampBegin(uint8_t* base, uint32_t control, double target) {
    selected_ramp = in_update && row.control && control == row.control_ptr;
    if (!selected_ramp) return;
    row.ramp = true; row.before = ReadGuestF32(base, control + 24); row.target = float(target);
}
void RampEnd(double value) { if (selected_ramp) row.ramp_result = float(value); selected_ramp = false; }
void RampLoaded(double value) { if (selected_ramp) row.before = float(value); }
void Accumulator(double value) { if (in_update && row.encoded) { row.accumulator = float(value); row.accumulator_valid = true; } }
void Branch(int branch, double rate) { if (selected_ramp) { row.branch = branch; row.rate = float(rate); } }
void EncodeBegin(uint8_t* base, uint32_t control) {
    if (!in_update || !row.control || control != row.control_ptr) return;
    row.encoded = true; row.pre = ReadGuestF32(base, control + 24);
}
void EncodeEnd(uint8_t* base, uint32_t control) {
    if (!in_update || !row.encoded || control != row.control_ptr) return;
    row.byte = int(int8_t(base[control + 131])); row.decoded = ReadGuestF32(base, control + 24);
}
void Vehicle(uint8_t* base, uint32_t vehicle) {
    if (!in_update || !row.control || !vehicle || vehicle != row.vehicle_ptr) return;
    row.vehicle = true; row.veh = ReadGuestF32(base, vehicle + 132);
    row.flags = ReadGuestU32(base, vehicle + 592); row.flags2 = ReadGuestU32(base, vehicle + 624);
}
void End(uint8_t* base) {
    if (!in_update) return;
    in_update = false;
    if (!base || !writer || !writer->IsOpen()) return;
    const auto now = Clock::now();
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
    const float raw = ReadGuestF32(base, kClock + 88), step = ReadGuestF32(base, kClock + 8);
    summary.Add({.step=step, .before=row.before, .encoded_input=row.pre, .decoded=row.decoded, .after=row.accumulator,
                 .has_ramp=row.ramp, .has_roundtrip=row.encoded, .has_after=row.accumulator_valid});
    ++tick;
    writer->Push(std::format("{},{},{},{},{},{},{},{:.9g},{:.9g},{},{},{:.9g},{:.9g},{:.9g},{:.9g},{},{:.9g},{},{:.9g},{:.9g},{},{:.9g},{},{},{},{:.9g}\n",
        tick, us, row.lx_valid, row.lx, row.control, row.index, row.valid, raw, step, row.ramp, row.branch,
        row.rate, row.target, row.before, row.ramp_result, row.encoded, row.pre, row.byte, row.decoded,
        row.after, row.vehicle, row.veh, row.flags, row.flags2, row.accumulator_valid, row.accumulator));
    if (now - since >= std::chrono::seconds(1)) {
        LARECOMP_APP_INFO("[steering-trace] updates={} quantized={} max_quantization={:.9g} discarded={} fully_discarded={} max_discarded={:.9g} step_min_ms={:.3f} step_max_ms={:.3f} dropped={}",
            summary.updates, summary.quantized, summary.max_quantization, summary.discarded, summary.fully_discarded, summary.max_discarded, summary.min_step * 1000,
            summary.max_step * 1000, writer->dropped());
        summary = {}; since = now;
    }
}
}

REX_EXTERN(__imp__rex_sub_822A2988);
REX_EXTERN(__imp__rex_sub_822A1EA8);
REX_EXTERN(__imp__rex_sub_822A3998);
REX_EXTERN(__imp__mcVehicleControlTick);
namespace {
constexpr uint32_t kPlayers = 0x82874374;
constexpr uint32_t kControlOffset = 896;
constexpr uint32_t kIdleTimer = 112;
constexpr int kMaxWakeLogLines = 8;

// A mouse turn on the road is player input for the game's idle camera: reset the local player's idle timer after its
// control update, so the timer starts again and the camera leaves its idle shot (mouse_look_core.h LookWakes).
void KeepAwakeFromMouse(uint8_t* base, uint32_t control) {
    if (!base || !control || !larecomp::mouselook::LookWakeFresh()) return;
    const uint32_t players = ReadGuestU32(base, kPlayers);
    if (!players) return;
    const uint32_t player = larecomp::guest::Call<uint32_t>(__imp__rex_sub_822A3998, players, 0u);
    const uint32_t local_control = player ? ReadGuestU32(base, player + kControlOffset) : 0;
    if (!local_control || local_control != control) return;
    const float before = ReadGuestF32(base, control + kIdleTimer);
    WriteGuestF32(base, control + kIdleTimer, 0.0f);
    static std::atomic<int> logged{0};
    if (before >= 1.0f && logged.fetch_add(1, std::memory_order_relaxed) < kMaxWakeLogLines)
        MC_INFO("[mouselook] idle camera timer reset by the mouse (was {:.1f} s)", before);
}
}  // namespace
extern "C" REX_FUNC(rex_sub_822A2988) {
    // The guest call may leave anything in r3, so keep the control pointer it was given before the call.
    const uint32_t control_arg = ctx.r3.u32;
    const bool on = mc::steering_trace::gate.Enabled(); const uint32_t control = on ? control_arg : 0;
    if (on) mc::steering_trace::ControlBegin(base, control);
    mc::pad_response::ControlScope response(base, control_arg);  // STEERING and TRIGGER RESPONSE act inside this update only
    __imp__rex_sub_822A2988(ctx, base);
    KeepAwakeFromMouse(base, control_arg);
    if (on) mc::steering_trace::ControlEnd(base, control);
}
extern "C" REX_FUNC(rex_sub_822A1EA8) {
    const bool on = mc::steering_trace::gate.Enabled(); const uint32_t control = on ? ctx.r3.u32 : 0;
    if (on) mc::steering_trace::EncodeBegin(base, control);
    __imp__rex_sub_822A1EA8(ctx, base);
    if (on) mc::steering_trace::EncodeEnd(base, control);
}
extern "C" REX_FUNC(mcVehicleControlTick) {
    const bool on = mc::steering_trace::gate.Enabled(); const uint32_t vehicle = on ? ctx.r3.u32 : 0;
    larecomp::race_rules::BeforeCarStep(ctx.r3.u32);
    __imp__mcVehicleControlTick(ctx, base);
    larecomp::race_rules::AfterCarStep();
    if (on) mc::steering_trace::Vehicle(base, vehicle);
}
#endif

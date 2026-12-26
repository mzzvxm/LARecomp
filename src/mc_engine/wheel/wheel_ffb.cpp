// See wheel_ffb.h.
//
// What can go wrong with force feedback is a wheel that fights its driver, and a bug here does
// that at several kilos of torque, so the safety rules come first and the physics second:
//
//   * One thread (the wheel thread) makes every device call. Commands arrive through a queue.
//   * Every command carries a generation. A stop, a reset, a device change or an emergency
//     bumps it, and queued commands from before are dropped: nothing waiting can restart a force.
//   * Forces are rate-limited and clamped, scaled by wheel_ffb_strength, and start at zero.
//   * Normal stop (the game window loses focus, the gamepad drives, the game stops sending
//     input frames): every effect to zero and stopped, nothing destroyed, resumes by itself.
//   * Emergency stop (panic cvar, repeated device errors, a call that hangs, device gone): gain to
//     zero, stop all, destroy. The engine stays disarmed until wheel_ffb_rearm is switched on, or until the game is started again.
//     There is no software guarantee against a driver that has stopped answering.
//   * The direction of positive force differs between wheels and drivers. The one force that can
//     do harm if that is wrong is the centring spring, so centring never depends on it: it is a
//     DirectInput spring condition, which by definition pulls towards the middle, and runs in the
//     wheel's firmware. Only the game's constant forces and vibrations use the measured sign
//     (wheel_ffb_sign=auto: short pushes once per device, only with the car standing and the wheel
//     still, one way and then the other, each limited by its own duration; if the wheel never moves
//     or the two disagree, the constant forces stay at zero and only the spring and damper play).
//
// Three DirectInput effects on one axis:
//   constant   the game's constant forces and vibrations (and everything, as a fallback, when the
//              wheel will not make the other two, or does not move for its spring), summed in software;
//   spring     centring: the game's own spring when it runs one, else ours (wheel_ffb_centering);
//   damper     the game's damper, else a light one of ours.
// A wheel can accept a spring and do nothing with it. After a constant force has moved one, its spring is tried too
// (wheel_ffb_spring=auto); if that moves nothing, centring and damping are made here.
// The conditions are updated a few times a second and only when they change.
//
// The device calls are the part that cannot be tried without a wheel. A virtual joystick has no
// force-feedback device, so there the engine runs "log only": the whole path up to the force is
// exercised and the force is written to the log instead of the device. wheel_ffb_selftest plays a
// staged test and logs every device call's result and the wheel's position, so a report from a real
// wheel says by itself whether force reached the rim.
//
// Why DirectInput and not SDL's haptic API: the SDL3 this exe links (the SDK's build) is built
// without haptic support. On Windows SDL's haptic is DirectInput underneath anyway, and works the
// same way this does: the joystick (read through SDL, in wheel_input.cpp) and the force-feedback
// device (here) are two separate DirectInput handles on the same wheel, the second one exclusive
// and in the background, which force feedback requires.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "wheel_ffb.h"

#include "settings/larecomp_settings.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <initguid.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "larecomp_log.h"

namespace larecomp::wheel::ffb {

namespace {

// ---------------------------------------------------------------------------
// Commands (any thread -> wheel thread)
// ---------------------------------------------------------------------------

enum class Op : uint8_t { kSet, kUpdate, kStart, kStop, kReset };

struct Cmd {
    Op op = Op::kSet;
    uint32_t generation = 0;
    int32_t id = 0;
    int32_t w[kEffectWords] = {};
};

struct Queue {
    std::mutex m;
    std::vector<Cmd> items;
    std::atomic<uint32_t> generation{1};
};

Queue& Q() {
    static Queue* q = new Queue();
    return *q;
}

void Push(const Cmd& c) {
    Queue& q = Q();
    std::lock_guard<std::mutex> l(q.m);
    // A guest that keeps posting while nothing drains (no wheel thread tick) must not grow without bound.
    if (q.items.size() < 4096) q.items.push_back(c);
}

// ---------------------------------------------------------------------------
// The end of the process (any thread -> wheel thread; StopForExit)
// ---------------------------------------------------------------------------

std::atomic<bool> g_exit_asked{false};     // the process is ending: no force may start again, and the device is released
std::atomic<bool> g_exit_stopped{false};   // the wheel thread did it
std::atomic<bool> g_device_open{false};    // a real force-feedback device is open (not log only), set by the wheel thread
std::atomic<int64_t> g_driven_ms{-1};       // NoteCarDriven; -1: never, and then no force is held back for it
std::atomic<int> g_pull{kNoPull};           // NoteCarDriven
#ifdef WHEEL_TEST_KEEPS_LOG
bool g_test_check = false;
#endif
std::atomic<Report> g_report{Report::kNotStarted};  // what the setup's test page says; outlives the device

void SetReport(Report r) { g_report.store(r, std::memory_order_release); }

// ---------------------------------------------------------------------------
// The mirror of the game's effects (wheel thread only)
// ---------------------------------------------------------------------------

enum class State { kNoDevice, kCalibrating, kArmed, kEmergency };

struct Engine {
    State state = State::kNoDevice;
    bool log_only = true;
    bool native = false;           // spring and damper effects exist on the device
    bool fx_running = false;       // the constant effect has been started
    bool nat_running = false;      // spring and damper started
    int sign = 1;                  // 0: direction unknown, no constant force
    uint32_t engine_gen = 1;
    std::unordered_map<int32_t, Fx> mirror;

    // Output
    float level = 0.0f;            // slewed constant force, -1..1, before sign and strength
    float steady = 0.0f;           // the game's endless constants, smoothed
    int last_sent = 0;
    int last_nat[6] = {0, 0, 0, 0, 0, 0};   // spring offset / coef / sat, damper coef / sat / unused (device units)
    Clock::time_point last_send{};
    Clock::time_point last_nat_send{};
    Clock::time_point last_trace{};
    Clock::time_point last_status{};
    Clock::time_point last_summary{};
    float peak_out = 0.0f;         // largest |force| in this summary interval, 0..1 of the wheel's full force
    uint32_t cmds_seen = 0;        // game commands applied in this interval
    int consecutive_failures = 0;
    bool paused = false;

    // Self-test
    Clock::time_point selftest_start{};   // 0 = not running
    bool selftest_done = false;
    Clock::time_point selftest_pos_log{};

    // Heartbeat
    uint64_t last_frame = 0;
    Clock::time_point last_frame_change{};

    // Position / speed
    float last_pos = 0.0f;
    float vel = 0.0f;
    Clock::time_point last_tick{};

    // Calibration of the constant force's sign (wheel_ffb_core.h)
    Calibration calib;
    float calib_pos0 = 0.0f;       // where the wheel was when the push began
    bool nudge_on = false;         // the constant effect is playing a nudge
    bool no_strength = false;      // not checked because wheel_ffb_strength was 0
    int retries = 0;               // automatic checks left after one that found no direction
    bool unanswered = false;       // no push of the last full check moved the wheel
    SpringCheck spring_check;
    bool springing = false;        // the calibration state is trying the spring, not the constant force
    bool spring_due = false;       // that was interrupted: again when the car stands
    bool spring_silent = false;    // the wheel moved for a constant force and not for its spring
    bool spring_push_on = false;
    int spring_percent = 0;
    bool by_wheel = false;         // centring and damping are the device's own effects (CentringByWheel)
    std::string steering_path;     // of the entry the wheel's steering is read from
    int entry = 0, entries = 1;    // which of the system's entries for this wheel is open (EntryOrder), of how many
    int reopened = 0;              // times it was opened again because no push moved the wheel
    bool kick = false;             // at the next open: reset the device and switch its motor on
    Clock::time_point retry_at{};  // a check of the direction is due from then; 0 = none
    std::string sign_mode;         // wheel_ffb_sign as it was last taken up
    bool assumed = false;          // sign is kUsualSign because the check could not tell
    SoftStart soft;
    Runaway runaway;
    Cap cap;
    int trips_seen = 0;
    bool was_cut = false;
    float share = 0.0f;            // of the game's push that reaches the wheel, as of the last tick
    int last_out = 0;              // the constant force last worked out, in device units
    bool off = false;              // runaways: no game push until the wheel is opened again

    uint16_t dev_vid = 0, dev_pid = 0;
    bool dev_virtual = false;
    bool rearm_seen = false;       // last value of wheel_ffb_rearm
    bool warned_unsupported = false;
    std::set<std::string> reported;  // device calls whose failure has been logged
};

Engine& E() {
    static Engine* e = new Engine();
    return *e;
}

const char* TypeName(int t) {
    switch (t) {
        case 1: return "constant";
        case 2: return "ramp";
        case 3: return "square";
        case 4: return "sine";
        case 5: return "triangle";
        case 6: return "saw-up";
        case 7: return "saw-down";
        case 8: return "spring";
        case 9: return "damper";
        default: return "?";
    }
}

bool Trace() { return larecomp::settings::wheel_ffb_trace.Get(); }
bool Selftesting(const Engine& e) { return e.selftest_start.time_since_epoch().count() != 0; }

// ---------------------------------------------------------------------------
// The force-feedback device (wheel thread)
// ---------------------------------------------------------------------------

constexpr int kFull = 32767;
constexpr int kDi = 10000;  // DirectInput's nominal range

// Times a call: one that takes this long means the driver has stopped answering.
class CallTimer {
 public:
    CallTimer() : t0_(Clock::now()) {}
    long long ms() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0_).count();
    }
 private:
    Clock::time_point t0_;
};

// Result of a device call: the first failure of each kind is always logged (with its HRESULT); successes only
// when the self-test or the trace is on.
bool Hr(Engine& e, const char* what, long hr) {
    const bool ok = hr >= 0;
    if (!ok) {
        if (e.reported.insert(what).second) {
            LARECOMP_APP_WARN("[wheel] ffb: {} failed: HRESULT 0x{:08X}", what, static_cast<uint32_t>(hr));
        }
    } else if (Selftesting(e) || Trace()) {
        LARECOMP_APP_INFO("[wheel] ffb: {} ok (0x{:08X})", what, static_cast<uint32_t>(hr));
    }
    return ok;
}

#ifdef _WIN32

// One DirectInput device with up to three effects on its first axis. DirectInput is loaded at run time
// (nothing to link), and the device gets a data format of a single axis because this handle never reads
// input: only an axis to attach the forces to.
struct Di {
    HMODULE lib = nullptr;
    IDirectInput8W* di = nullptr;
    IDirectInputDevice8W* dev = nullptr;
    IDirectInputEffect* effect = nullptr;   // constant force
    IDirectInputEffect* spring = nullptr;
    IDirectInputEffect* damper = nullptr;
    HWND helper = nullptr;
    DICONSTANTFORCE cf{};
    DICONDITION sc{};
    DICONDITION dc{};
    DIEFFECT eff{};
    DIEFFECT seff{};
    DIEFFECT deff{};
    LONG axis = 0;       // effect axis: object offset 0 in the data format below
    LONG dir = 0;
    DWORD ff_period_us = 0;
    DWORD ff_step_us = 0;  // the finest step of time it says it counts in
};

struct FindCtx {
    DWORD product = 0;  // MAKELONG(vendor, product), how DirectInput builds a product GUID
    std::vector<DIDEVICEINSTANCEW> found;
};

BOOL CALLBACK FindDevice(LPCDIDEVICEINSTANCEW inst, LPVOID ref) {
    auto* ctx = static_cast<FindCtx*>(ref);
    if (inst->guidProduct.Data1 == ctx->product) ctx->found.push_back(*inst);
    return DIENUM_CONTINUE;
}

// The system's path for a DirectInput device, as SDL reports it for a joystick (ASCII); empty when it will not say.
std::string EntryPath(IDirectInput8W* di, const GUID& instance) {
    IDirectInputDevice8W* dev = nullptr;
    if (FAILED(di->CreateDevice(instance, &dev, nullptr)) || !dev) return {};
    DIPROPGUIDANDPATH p = {};
    p.diph.dwSize = sizeof(p);
    p.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    p.diph.dwHow = DIPH_DEVICE;
    std::string out;
    if (SUCCEEDED(dev->GetProperty(DIPROP_GUIDANDPATH, &p.diph))) {
        for (const wchar_t* c = p.wszPath; *c; ++c) out += static_cast<char>(*c);
    }
    dev->Release();
    return out;
}

typedef HRESULT(WINAPI* DirectInput8CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

void ReleaseEffect(IDirectInputEffect*& fx) {
    if (!fx) return;
    fx->Stop();
    fx->Unload();
    fx->Release();
    fx = nullptr;
}

void DiRelease(Di& d) {
    ReleaseEffect(d.effect);
    ReleaseEffect(d.spring);
    ReleaseEffect(d.damper);
    if (d.dev) {
        d.dev->SendForceFeedbackCommand(DISFFC_STOPALL);
        d.dev->Unacquire();
        d.dev->Release();
        d.dev = nullptr;
    }
    if (d.di) {
        d.di->Release();
        d.di = nullptr;
    }
    if (d.helper) {
        DestroyWindow(d.helper);
        d.helper = nullptr;
    }
    if (d.lib) {
        FreeLibrary(d.lib);
        d.lib = nullptr;
    }
}

void FillEffect(Di& d, DIEFFECT& e, void* params, DWORD cb) {
    e = DIEFFECT{};
    e.dwSize = sizeof(DIEFFECT);
    e.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    e.dwDuration = INFINITE;
    e.dwSamplePeriod = 0;
    e.dwGain = DI_FFNOMINALMAX;
    e.dwTriggerButton = DIEB_NOTRIGGER;
    e.dwTriggerRepeatInterval = 0;
    e.cAxes = 1;
    e.rgdwAxes = reinterpret_cast<LPDWORD>(&d.axis);
    e.rglDirection = &d.dir;
    e.lpEnvelope = nullptr;
    e.cbTypeSpecificParams = cb;
    e.lpvTypeSpecificParams = params;
    e.dwStartDelay = 0;
}

// What the device itself says about its force feedback: a base with its motor off or a safety switch open accepts
// every effect and plays none.
std::string FfState(IDirectInputDevice8W* dev) {
    DWORD s = 0;
    if (!dev || FAILED(dev->GetForceFeedbackState(&s))) return "unknown";
    static constexpr struct { DWORD bit; const char* name; } kNames[] = {
        {DIGFFS_EMPTY, "empty"}, {DIGFFS_STOPPED, "stopped"}, {DIGFFS_PAUSED, "paused"},
        {DIGFFS_ACTUATORSON, "actuators on"}, {DIGFFS_ACTUATORSOFF, "actuators OFF"}, {DIGFFS_POWERON, "power on"},
        {DIGFFS_POWEROFF, "power OFF"}, {DIGFFS_SAFETYSWITCHOFF, "safety switch OFF"},
        {DIGFFS_USERFFSWITCHOFF, "force switch OFF"}, {DIGFFS_DEVICELOST, "device lost"}};
    std::string out;
    for (const auto& n : kNames) {
        if (s & n.bit) out += (out.empty() ? "" : ", ") + std::string(n.name);
    }
    return out.empty() ? "nothing reported" : out;
}

// Finds the force-feedback device for vendor:product, takes it exclusively and creates the effects.
bool DiOpen(Engine& e, Di& d, uint16_t vid, uint16_t pid) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // already initialised on this thread is fine
    d.lib = LoadLibraryW(L"dinput8.dll");
    if (!d.lib) {
        LARECOMP_APP_WARN("[wheel] ffb: dinput8.dll is not available");
        SetReport(Report::kNoDevice);
        return false;
    }
    auto create = reinterpret_cast<DirectInput8CreateFn>(GetProcAddress(d.lib, "DirectInput8Create"));
    if (!create || !Hr(e, "DirectInput8Create", create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION,
                                                       IID_IDirectInput8W, reinterpret_cast<void**>(&d.di), nullptr))) {
        return false;
    }
    FindCtx ctx;
    ctx.product = MAKELONG(vid, pid);
    d.di->EnumDevices(DI8DEVCLASS_GAMECTRL, FindDevice, &ctx, DIEDFL_ATTACHEDONLY | DIEDFL_FORCEFEEDBACK);
    if (ctx.found.empty()) {
        LARECOMP_APP_INFO("[wheel] ffb: DirectInput lists no force-feedback device for {:04x}:{:04x}", vid, pid);
        SetReport(Report::kNoDevice);
        return false;
    }
    size_t pick = 0;
    e.entries = int(ctx.found.size());
    if (e.entries > 1) {
        std::vector<std::string> paths;
        for (const DIDEVICEINSTANCEW& i : ctx.found) paths.push_back(EntryPath(d.di, i.guidInstance));
        pick = size_t(EntryOrder(paths, e.steering_path)[size_t(e.entry % e.entries)]);
        LARECOMP_APP_INFO("[wheel] ffb: {} force-feedback entries for this wheel; using '{}' (the steering is read "
                          "from '{}')", e.entries, paths[pick], e.steering_path);
    }
    const DIDEVICEINSTANCEW& chosen = ctx.found[pick];
    const wchar_t* name = chosen.tszProductName;
    if (!Hr(e, "CreateDevice", d.di->CreateDevice(chosen.guidInstance, &d.dev, nullptr))) return false;

    // One axis, absolute, at offset 0.
    static DIOBJECTDATAFORMAT obj = {&GUID_XAxis, 0, DIDFT_AXIS | DIDFT_ANYINSTANCE, 0};
    DIDATAFORMAT fmt = {};
    fmt.dwSize = sizeof(fmt);
    fmt.dwObjSize = sizeof(DIOBJECTDATAFORMAT);
    fmt.dwFlags = DIDF_ABSAXIS;
    fmt.dwDataSize = 4;
    fmt.dwNumObjs = 1;
    fmt.rgodf = &obj;
    if (!Hr(e, "SetDataFormat", d.dev->SetDataFormat(&fmt))) return false;

    // Force feedback needs exclusive access, and a window; a hidden one of our own is enough.
    d.helper = CreateWindowExW(0, L"STATIC", L"larecomp wheel ffb", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    if (!d.helper || !Hr(e, "SetCooperativeLevel(exclusive, background)",
                         d.dev->SetCooperativeLevel(d.helper, DISCL_EXCLUSIVE | DISCL_BACKGROUND))) {
        LARECOMP_APP_WARN("[wheel] ffb: could not take the wheel exclusively (is another program using its "
                          "force feedback?)");
        SetReport(Report::kBusy);
        return false;
    }

    // The driver's own centring spring: off whenever this program centres the wheel (two springs fight),
    // on only when centring is switched off and wheel_ffb_autocenter asks for it. Has to be set before the
    // device is acquired.
    const bool driver_spring = larecomp::settings::wheel_ffb_centering.Get() <= 0 && larecomp::settings::wheel_ffb_autocenter.Get();
    DIPROPDWORD ac = {};
    ac.diph.dwSize = sizeof(ac);
    ac.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    ac.diph.dwObj = 0;
    ac.diph.dwHow = DIPH_DEVICE;
    ac.dwData = driver_spring ? DIPROPAUTOCENTER_ON : DIPROPAUTOCENTER_OFF;
    Hr(e, "SetProperty(DIPROP_AUTOCENTER)", d.dev->SetProperty(DIPROP_AUTOCENTER, &ac.diph));
    DIPROPDWORD gain = ac;
    gain.dwData = kDi;
    Hr(e, "SetProperty(DIPROP_FFGAIN)", d.dev->SetProperty(DIPROP_FFGAIN, &gain.diph));

    if (!Hr(e, "Acquire", d.dev->Acquire())) {
        LARECOMP_APP_WARN("[wheel] ffb: could not acquire the wheel exclusively");
        SetReport(Report::kBusy);
        return false;
    }

    // A wheel that no push moved: start it clean with its motor on, before any effect exists. Some bases may wait to
    // be told. Not done for a wheel that answers.
    if (e.kick) {
        Hr(e, "SendForceFeedbackCommand(reset)", d.dev->SendForceFeedbackCommand(DISFFC_RESET));
        Hr(e, "SendForceFeedbackCommand(actuators on)", d.dev->SendForceFeedbackCommand(DISFFC_SETACTUATORSON));
    }

    DIDEVCAPS caps = {};
    caps.dwSize = sizeof(caps);
    if (SUCCEEDED(d.dev->GetCapabilities(&caps))) {
        d.ff_period_us = caps.dwFFSamplePeriod;
        d.ff_step_us = caps.dwFFMinTimeResolution;
        LARECOMP_APP_INFO("[wheel] ffb: DirectInput force-feedback device '{}' open: axes {}, buttons {}, "
                          "sample period {} us, min time resolution {} us, driver spring {}",
                          std::string(name, name + std::wcslen(name)), caps.dwAxes, caps.dwButtons,
                          caps.dwFFSamplePeriod, caps.dwFFMinTimeResolution, driver_spring ? "on" : "off");
    }

    d.axis = 0;  // DIJOFS_X: the offset of the one object in the data format
    d.dir = 0;
    d.cf.lMagnitude = 0;
    FillEffect(d, d.eff, &d.cf, sizeof(DICONSTANTFORCE));
    if (!Hr(e, "CreateEffect(constant force)", d.dev->CreateEffect(GUID_ConstantForce, &d.eff, &d.effect, nullptr)) ||
        !d.effect) {
        LARECOMP_APP_WARN("[wheel] ffb: the wheel cannot play a constant force, which is the least this needs; "
                          "force feedback is off for this device");
        d.effect = nullptr;
        SetReport(Report::kNoConstant);
        return false;
    }

    // Centring and damping as native conditions, at zero until something asks for them. A wheel that refuses
    // them still works: the same forces are then summed into the constant one in software.
    d.sc = DICONDITION{};
    d.dc = DICONDITION{};
    FillEffect(d, d.seff, &d.sc, sizeof(DICONDITION));
    FillEffect(d, d.deff, &d.dc, sizeof(DICONDITION));
    const bool spring_ok = Hr(e, "CreateEffect(spring)", d.dev->CreateEffect(GUID_Spring, &d.seff, &d.spring, nullptr)) && d.spring;
    const bool damper_ok = Hr(e, "CreateEffect(damper)", d.dev->CreateEffect(GUID_Damper, &d.deff, &d.damper, nullptr)) && d.damper;
    if (!spring_ok) d.spring = nullptr;
    if (!damper_ok) d.damper = nullptr;
    e.native = spring_ok;   // centring is the one that matters; a missing damper is only a missing damper
    LARECOMP_APP_INFO("[wheel] ffb: effects: constant ok, spring {}, damper {} -> centring is {}",
                      spring_ok ? "ok" : "NOT AVAILABLE", damper_ok ? "ok" : "not available",
                      spring_ok ? "native (the wheel's firmware)" : "done in software through the constant force");
    LARECOMP_APP_INFO("[wheel] ffb: the device reports: {}", FfState(d.dev));
    return true;
}

// Sets the level (-kFull..kFull) on the constant effect. DirectInput's nominal range is +-10000.
long DiSetLevel(Di& d, int level) {
    if (!d.effect) return -1;
    d.cf.lMagnitude = static_cast<LONG>(std::clamp(level, -kFull, kFull)) * kDi / kFull;
    return d.effect->SetParameters(&d.eff, DIEP_TYPESPECIFICPARAMS);
}

// Sets a condition effect: offset, coefficient (one for both sides), saturation, all in DirectInput units.
long DiSetCondition(IDirectInputEffect* fx, DIEFFECT& eff, DICONDITION& c, int offset, int coef, int sat) {
    if (!fx) return -1;
    c.lOffset = offset;
    c.lPositiveCoefficient = coef;
    c.lNegativeCoefficient = coef;
    c.dwPositiveSaturation = static_cast<DWORD>(std::clamp(sat, 0, kDi));
    c.dwNegativeSaturation = static_cast<DWORD>(std::clamp(sat, 0, kDi));
    c.lDeadBand = 0;
    return fx->SetParameters(&eff, DIEP_TYPESPECIFICPARAMS);
}

Di g_di;
#else
struct Di {};
bool DiOpen(Engine&, Di&, uint16_t, uint16_t) { return false; }
void DiRelease(Di&) {}
#endif

void EmergencyStop(Engine& e, const char* why);

void BumpGeneration(Engine& e) {
    e.engine_gen = Q().generation.fetch_add(1, std::memory_order_acq_rel) + 1;
}

bool UsesWheelSpring(const Engine& e) {
    if (e.assumed) return e.native;  // centring is never made from a force whose direction is a guess
    return CentringByWheel(e.native, larecomp::settings::wheel_ffb_spring.Get(), e.spring_silent);
}

// A nudge: the constant effect with a duration of its own, so that it ends even if this thread stalls. `endless` is
// for another try on a wheel that no timed push moved: this thread alone ends that one.
void StartNudge(Engine& e, int level, bool endless) {
#ifdef _WIN32
    if (e.log_only || !g_di.effect) return;
    g_di.eff.dwDuration = endless ? INFINITE : NudgeDurationUs(g_di.ff_step_us);
    g_di.cf.lMagnitude = static_cast<LONG>(std::clamp(level, -kFull, kFull)) * kDi / kFull;
    CallTimer t;
    e.nudge_on = true;
    if (!Hr(e, "SetParameters(nudge)", g_di.effect->SetParameters(&g_di.eff, DIEP_DURATION | DIEP_TYPESPECIFICPARAMS)) ||
        !Hr(e, "Start(nudge)", g_di.effect->Start(1, 0))) {
        if (++e.consecutive_failures >= 3) EmergencyStop(e, "the force effect would not start");
        return;
    }
    if (t.ms() > 100) EmergencyStop(e, "starting the effect took too long: the device is not answering");
#else
    (void)e;
    (void)level;
    (void)endless;
#endif
}

// Stops the nudge and gives the effect back its endless duration.
void EndNudge(Engine& e) {
    if (!e.nudge_on) return;
    e.nudge_on = false;
#ifdef _WIN32
    if (e.log_only || !g_di.effect) return;
    Hr(e, "Stop(nudge)", g_di.effect->Stop());
    g_di.cf.lMagnitude = 0;
    g_di.eff.dwDuration = INFINITE;
    if (!Hr(e, "SetParameters(after nudge)",
            g_di.effect->SetParameters(&g_di.eff, DIEP_DURATION | DIEP_TYPESPECIFICPARAMS))) {
        EmergencyStop(e, "the force effect could not be put back after a nudge");
    }
#endif
}

// The device's spring and damper to zero and stopped.
void StopConditions(Engine& e) {
    std::memset(e.last_nat, 0, sizeof(e.last_nat));
#ifdef _WIN32
    if (!e.log_only && e.nat_running) {
        if (g_di.spring) {
            DiSetCondition(g_di.spring, g_di.seff, g_di.sc, 0, 0, 0);
            Hr(e, "Stop(spring)", g_di.spring->Stop());
        }
        if (g_di.damper) {
            DiSetCondition(g_di.damper, g_di.deff, g_di.dc, 0, 0, 0);
            Hr(e, "Stop(damper)", g_di.damper->Stop());
        }
    }
#endif
    e.nat_running = false;
}

// The spring test's push: the spring centred at `target`, full stiffness, held to `percent` of full force, for a
// time of its own.
void StartSpringPush(Engine& e, int percent, float target) {
#ifdef _WIN32
    if (e.log_only || !g_di.spring) return;
    DICONDITION& c = g_di.sc;
    c = DICONDITION{};
    c.lOffset = static_cast<LONG>(std::clamp(target, -1.0f, 1.0f) * kDi);
    c.lPositiveCoefficient = c.lNegativeCoefficient = kDi;
    c.dwPositiveSaturation = c.dwNegativeSaturation = static_cast<DWORD>(std::clamp(percent, 0, 100) * kDi / 100);
    g_di.seff.dwDuration = NudgeDurationUs(g_di.ff_step_us);
    CallTimer t;
    e.spring_push_on = true;
    if (!Hr(e, "SetParameters(spring test)",
            g_di.spring->SetParameters(&g_di.seff, DIEP_DURATION | DIEP_TYPESPECIFICPARAMS)) ||
        !Hr(e, "Start(spring test)", g_di.spring->Start(1, 0))) {
        if (++e.consecutive_failures >= 3) EmergencyStop(e, "the spring would not start");
        return;
    }
    if (t.ms() > 100) EmergencyStop(e, "starting the spring took too long: the device is not answering");
#else
    (void)e;
    (void)percent;
    (void)target;
#endif
}

void EndSpringPush(Engine& e) {
    if (!e.spring_push_on) return;
    e.spring_push_on = false;
#ifdef _WIN32
    if (e.log_only || !g_di.spring) return;
    Hr(e, "Stop(spring test)", g_di.spring->Stop());
    g_di.seff.dwDuration = INFINITE;
    g_di.sc = DICONDITION{};
    if (!Hr(e, "SetParameters(after spring test)",
            g_di.spring->SetParameters(&g_di.seff, DIEP_DURATION | DIEP_TYPESPECIFICPARAMS))) {
        EmergencyStop(e, "the spring could not be put back after its test");
    }
#endif
}

// Every effect to zero and stopped, nothing destroyed.
void NormalStop(Engine& e) {
    e.last_out = 0;
    EndNudge(e);
    EndSpringPush(e);
    if (e.state == State::kEmergency) return;
    e.level = 0.0f;
    e.last_sent = 0;
#ifdef _WIN32
    if (!e.log_only && g_di.effect && e.fx_running) {
        DiSetLevel(g_di, 0);
        Hr(e, "Stop(constant)", g_di.effect->Stop());
    }
#endif
    StopConditions(e);
    e.fx_running = false;
}

bool EnsureRunning(Engine& e) {
#ifdef _WIN32
    if (e.log_only || !g_di.effect) return true;
    if (e.fx_running) return true;
    CallTimer t;
    const long hr = g_di.effect->Start(1, 0);
    const bool ok = Hr(e, "Start(constant)", hr);
    if (t.ms() > 100) {
        EmergencyStop(e, "starting the effect took too long: the device is not answering");
        return false;
    }
    if (!ok) {
        if (++e.consecutive_failures >= 3) EmergencyStop(e, "the force effect would not start");
        return false;
    }
    e.fx_running = true;
    e.consecutive_failures = 0;
#else
    (void)e;
#endif
    return true;
}

void SendLevel(Engine& e, int level, Clock::time_point now) {
    if (e.state != State::kArmed && e.state != State::kCalibrating) return;
#ifdef _WIN32
    if (!e.log_only && g_di.effect) {
        if (!EnsureRunning(e)) return;
        CallTimer t;
        const long hr = DiSetLevel(g_di, level);
        const bool ok = Hr(e, "SetParameters(constant)", hr);
        if (t.ms() > 100) {
            EmergencyStop(e, "updating the force took too long: the device is not answering");
            return;
        }
        if (!ok) {
            if (++e.consecutive_failures >= 3) EmergencyStop(e, "three force updates in a row failed");
            return;
        }
        e.consecutive_failures = 0;
        e.last_sent = level;
        e.last_send = now;
        if (Trace() && now - e.last_trace > std::chrono::milliseconds(250)) {
            e.last_trace = now;
            LARECOMP_APP_INFO("[wheel] ffb force {} ({:.0f}%)", level, 100.0f * level / kFull);
        }
        return;
    }
#endif
    // Log only: the force the wheel would have got.
    if (Trace() && std::abs(level - e.last_sent) > kFull / 50 &&
        now - e.last_trace > std::chrono::milliseconds(250)) {
        e.last_trace = now;
        LARECOMP_APP_INFO("[wheel] ffb force {} ({:.0f}%) (log only: no force-feedback device)", level,
                          100.0f * level / kFull);
    }
    e.last_sent = level;
}

// Plays the spring and the damper natively (device units). Updates only when something changed enough, and at
// most ten times a second: a condition effect is rewritten in the wheel's firmware, not streamed.
void SendConditions(Engine& e, const Mix& m, float strength, Clock::time_point now, bool force) {
    if (e.state != State::kArmed && e.state != State::kCalibrating) return;
    auto dev = [&](const Cond& c, int* coef, int* sat) {
        *coef = c.on ? static_cast<int>(std::lround(std::clamp(c.k, 0.0f, 1.0f) * kDi)) : 0;
        *sat = c.on ? static_cast<int>(std::lround(std::clamp(c.sat * strength, 0.0f, 1.0f) * kDi)) : 0;
    };
    int sc, ss, dc, ds;
    dev(m.spring, &sc, &ss);
    dev(m.damper, &dc, &ds);
    const int so = m.spring.on ? static_cast<int>(std::lround(std::clamp(m.spring.off, -1.0f, 1.0f) * kDi)) : 0;
    const int now_v[6] = {so, sc, ss, dc, ds, 0};
    bool changed = false;
    for (int i = 0; i < 5; ++i) changed = changed || std::abs(now_v[i] - e.last_nat[i]) >= 200;
    const bool turning_off = (ss == 0 && e.last_nat[2] != 0) || (ds == 0 && e.last_nat[4] != 0);
    if (!force && !turning_off && (!changed || now - e.last_nat_send < std::chrono::milliseconds(100))) return;

#ifdef _WIN32
    if (!e.log_only && e.by_wheel) {
        if (!e.nat_running) {
            if (g_di.spring) Hr(e, "Start(spring)", g_di.spring->Start(1, 0));
            if (g_di.damper) Hr(e, "Start(damper)", g_di.damper->Start(1, 0));
            e.nat_running = true;
        }
        CallTimer t;
        if (g_di.spring) Hr(e, "SetParameters(spring)", DiSetCondition(g_di.spring, g_di.seff, g_di.sc, so, sc, ss));
        if (g_di.damper) Hr(e, "SetParameters(damper)", DiSetCondition(g_di.damper, g_di.deff, g_di.dc, 0, dc, ds));
        if (t.ms() > 100) {
            EmergencyStop(e, "updating the spring took too long: the device is not answering");
            return;
        }
    }
#endif
    std::memcpy(e.last_nat, now_v, sizeof(e.last_nat));
    e.last_nat_send = now;
    if (Trace()) {
        LARECOMP_APP_INFO("[wheel] ffb conditions{}: spring off {:+d} coef {} sat {} | damper coef {} sat {}",
                          e.log_only ? " (log only)" : (e.by_wheel ? " (native)" : " (software)"), so, sc, ss, dc, ds);
    }
}

// Stop, destroy, gain to zero where the wheel has it, then stay disarmed.
void EmergencyStop(Engine& e, const char* why) {
    e.nudge_on = false;  // the gain goes to zero and the effect is released below
    e.spring_push_on = false;
    e.springing = false;
    LARECOMP_APP_ERROR("[wheel] FFB EMERGENCY STOP: {}. Force feedback is disarmed; switch "
                       "wheel_ffb_rearm on to arm it again, or start the game again.", why);
    e.level = 0.0f;
    e.last_sent = 0;
    e.last_out = 0;
    std::memset(e.last_nat, 0, sizeof(e.last_nat));
#ifdef _WIN32
    if (g_di.dev) {
        // Gain first: it silences every effect at once, whatever state the ones we made are in.
        DIPROPDWORD gain = {};
        gain.diph.dwSize = sizeof(gain);
        gain.diph.dwHeaderSize = sizeof(DIPROPHEADER);
        gain.diph.dwHow = DIPH_DEVICE;
        gain.dwData = 0;
        g_di.dev->SetProperty(DIPROP_FFGAIN, &gain.diph);
        g_di.dev->SendForceFeedbackCommand(DISFFC_STOPALL);
        ReleaseEffect(g_di.effect);
        ReleaseEffect(g_di.spring);
        ReleaseEffect(g_di.damper);
    }
#endif
    e.fx_running = false;
    e.nat_running = false;
    e.native = false;
    e.state = State::kEmergency;
    SetReport(larecomp::settings::wheel_ffb_panic.Get() ? Report::kPanic : Report::kStopped);
    e.mirror.clear();
    e.selftest_start = {};
    BumpGeneration(e);
    e.rearm_seen = larecomp::settings::wheel_ffb_rearm.Get();
}

void CloseDevice(Engine& e) {
#ifdef _WIN32
    DiRelease(g_di);
    g_di = Di{};
#endif
    g_device_open.store(false, std::memory_order_release);
    e.nudge_on = false;  // releasing the effect stopped it
    e.spring_push_on = false;
    e.springing = false;
    e.spring_due = false;
    e.fx_running = false;
    e.nat_running = false;
    e.native = false;
    e.log_only = true;
}

void OpenDevice(Engine& e, bool virtual_device, uint16_t vid, uint16_t pid) {
    e.log_only = true;
    e.native = false;
    if (virtual_device) {
        LARECOMP_APP_INFO("[wheel] ffb: virtual wheel: force feedback output is log only");
        e.native = true;  // so the log-only run plays the conditions as the real path would
        return;
    }
#ifdef _WIN32
    g_di = Di{};
    SetReport(Report::kBusy);  // for a step that fails without a reason of its own
    if (DiOpen(e, g_di, vid, pid)) {
        e.log_only = false;
        g_device_open.store(true, std::memory_order_release);
    } else {
        DiRelease(g_di);
        g_di = Di{};
        e.native = false;
        LARECOMP_APP_INFO("[wheel] ffb: no force-feedback device: force feedback output is log only");
    }
#else
    (void)vid; (void)pid;
    SetReport(Report::kNotHere);
    LARECOMP_APP_INFO("[wheel] ffb: force feedback is Windows only here: log only");
#endif
}

// ---------------------------------------------------------------------------
// Mirror and force
// ---------------------------------------------------------------------------

int64_t Millis(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
}

void Apply(Engine& e, const Cmd& c, Clock::time_point now) {
    switch (c.op) {
        case Op::kReset:
            e.mirror.clear();
            e.level = 0.0f;
            e.steady = 0.0f;
            if (Trace()) LARECOMP_APP_INFO("[wheel] ffb reset: every effect dropped");
            break;
        case Op::kSet:
        case Op::kUpdate: {
            const bool fresh = WriteEffect(e.mirror, c.w, c.op == Op::kUpdate, Millis(now));
            if (Trace() && fresh) {
                LARECOMP_APP_INFO("[wheel] ffb effect {} = {} (dur {} ms)", c.w[0], TypeName(c.w[1]), c.w[4]);
            }
            break;
        }
        case Op::kStart:
            StartEffect(e.mirror, c.id, Millis(now));
            break;
        case Op::kStop:
            StopEffect(e.mirror, c.id);
            break;
    }
}

// The conditions as force, for a wheel that will not play them itself: summed into the constant force.
// (This one does use the measured sign, like everything that goes through the constant effect.)
float Fold(const Mix& m, float pos, float vel) {
    float f = 0.0f;
    if (m.spring.on) {
        const float x = pos - m.spring.off;
        f += std::clamp(-x * m.spring.k * m.spring.soft_gain, -m.spring.sat, m.spring.sat);
    }
    if (m.damper.on) {
        f += std::clamp(-std::clamp(vel / 3.0f, -1.0f, 1.0f) * m.damper.k, -m.damper.sat, m.damper.sat);
    }
    return f;
}

void Arm(Engine& e, Clock::time_point now) {
    e.state = State::kArmed;
    e.level = 0.0f;
    e.last_frame_change = now;
    // A real wheel that could not be opened keeps the reason why; a made-up one (virtual) counts as working.
    e.springing = false;
    e.by_wheel = UsesWheelSpring(e);
    if (!e.log_only || e.dev_virtual) {
        SetReport(e.assumed ? (e.unanswered ? Report::kNoAnswer : Report::kAssumed)
                            : ReportArmed(e.by_wheel, e.sign));
    }
    LARECOMP_APP_INFO("[wheel] ffb armed (constant sign {}{}, strength {}%, centring {}%{})",
                      e.sign > 0 ? "normal" : e.sign < 0 ? "inverted" : "unknown: no constant force",
                      e.assumed ? " (assumed)" : "",
                      larecomp::settings::wheel_ffb_strength.Get(), larecomp::settings::wheel_ffb_centering.Get(), e.log_only ? ", log only" : "");
    if (larecomp::settings::wheel_ffb_selftest.Get() && !e.selftest_done) {
        e.selftest_start = now;
        e.selftest_pos_log = {};
        LARECOMP_APP_INFO("[wheel] ffb SELF-TEST starts: a push one way (0.5 s), the other way (0.5 s), then 2 s of "
                          "centring spring (turn the wheel a little and let go), then 1 s of damper. Every device call "
                          "and the wheel's position are logged.");
    }
}

void StartCalibration(Engine& e, Clock::time_point now) {
    e.retry_at = {};
    e.no_strength = false;
    e.assumed = false;
    e.springing = false;
    e.spring_due = false;
    const std::string mode = larecomp::settings::wheel_ffb_sign.Get();
    e.sign_mode = mode;
    bool checks = !e.log_only;
#ifdef WHEEL_TEST_KEEPS_LOG
    checks = checks || g_test_check;  // the made-up wheel is checked like a real one, and never moves
#endif
    if (mode == "normal" || mode == "inverted" || !checks) {
        e.sign = mode == "inverted" ? -1 : 1;
        Arm(e, now);
        return;
    }
    const int strength = std::clamp(larecomp::settings::wheel_ffb_strength.Get(), 0, 100);
    if (strength == 0) {
        e.sign = 0;
        e.no_strength = true;
        Arm(e, now);
        return;
    }
    e.state = State::kCalibrating;
    SetReport(Report::kChecking);
    const bool strong = NeedsStrongNudge(e.dev_vid, e.dev_pid);
    e.calib.Start(Millis(now), 0.0f, strong, strength);  // the first tick takes the wheel's position as the start
    LARECOMP_APP_INFO("[wheel] ffb: will check which way a positive constant force turns the wheel with short nudges "
                      "of up to {}%, once the car stands still and the wheel is let go",
                      NudgePercent((strong ? kPushCount : kGentlePushCount) - 1, strength));
}

// No nudge while it could surprise someone, or while nothing is heard from the wheel.
bool NudgeAllowed(const TickIn& in) {
    return larecomp::settings::wheel_ffb.Get() && in.focused && in.driving && in.reading && !in.car_moving;
}

// Closes the device and opens the entry `entry`. False when it would not open.
bool Reopen(Engine& e, int entry) {
    NormalStop(e);
    CloseDevice(e);
    e.entry = entry;
    OpenDevice(e, e.dev_virtual, e.dev_vid, e.dev_pid);
    return !e.log_only;
}

// The wheel moved for a constant force: now its own spring, with the next push up of the same ladder.
void StartSpringCheck(Engine& e, Clock::time_point now, float pos) {
    e.state = State::kCalibrating;
    e.springing = true;
    e.spring_due = false;
    e.spring_check.Start(Millis(now), pos, e.spring_percent);
}

void SpringTick(Engine& e, const TickIn& in) {
    const SpringCheck::Out out = e.spring_check.Tick(Millis(in.now), in.pos_raw, NudgeAllowed(in));
    if (out.set && out.percent != 0) {
        e.calib_pos0 = in.pos_raw;
        LARECOMP_APP_INFO("[wheel] ffb: trying the wheel's own spring towards {:+.2f}, up to {}% (the wheel is at {:+.3f})",
                          out.target, out.percent, in.pos_raw);
        StartSpringPush(e, out.percent, out.target);
        return;
    }
    if (out.set) {
        EndSpringPush(e);
        if (e.state == State::kEmergency) return;
        LARECOMP_APP_INFO("[wheel] ffb: the spring moved the wheel {:+.4f}", in.pos_raw - e.calib_pos0);
    }
    switch (out.result) {
        case SpringCheck::Result::kRunning: return;
        case SpringCheck::Result::kLater:
            if (!larecomp::settings::wheel_ffb.Get()) return;
            e.spring_due = true;
            break;
        case SpringCheck::Result::kSilent:
            e.spring_silent = true;
            LARECOMP_APP_WARN("[wheel] ffb: the wheel doesn't answer its own centring spring: the game makes "
                              "centring and damping itself");
            break;
        case SpringCheck::Result::kAnswers:
        case SpringCheck::Result::kUnknown: break;
    }
    Arm(e, in.now);
}

void CalibrationTick(Engine& e, const TickIn& in) {
    if (e.springing) {
        SpringTick(e, in);
        return;
    }
    const Calibration::Out out = e.calib.Tick(Millis(in.now), in.pos_raw, NudgeAllowed(in));
    if (out.set && out.percent != 0) {
        e.calib_pos0 = in.pos_raw;
        LARECOMP_APP_INFO("[wheel] ffb: nudge {}: {:+d}% for up to 0.3 s (the wheel is at {:+.3f})", e.calib.step() + 1,
                          out.percent, in.pos_raw);
        StartNudge(e, kFull * out.percent / 100, e.unanswered && std::abs(out.percent) <= kPushes[kGentlePushCount - 1]);
        return;
    }
    if (out.set) {
        EndNudge(e);
        if (e.state == State::kEmergency) return;
        LARECOMP_APP_INFO("[wheel] ffb: the nudge moved the wheel {:+.4f}", in.pos_raw - e.calib_pos0);
    }
    if (out.result == Calibration::Result::kRunning) return;
    if (out.result == Calibration::Result::kLater) {
        // A wheel replugged on the road must not stay limp: centring and damping now, the check at the next chance.
        // With force feedback switched off it goes on waiting, so that nothing is played.
        if (!larecomp::settings::wheel_ffb.Get()) return;
        e.sign = kUsualSign;
        e.retry_at = in.now;
        Arm(e, in.now);
        e.assumed = true;
        SetReport(Report::kChecking);
        return;
    }
    e.sign = e.calib.sign();
    if (e.sign != 0) {
        e.unanswered = false;
    } else if (e.calib.unanswered()) {
        e.unanswered = true;
    }
    if (e.sign == 0) {
        // No force at all is what a player takes for a broken wheel, and the other direction runs to full lock.
        e.sign = kUsualSign;
        e.assumed = true;
        LARECOMP_APP_WARN(
            "[wheel] ffb: could not tell which way a positive constant force turns the wheel ({}). The usual direction "
            "is used (inverted). If the wheel pushes into the turn, set wheel_ffb_sign to normal; to check again, let go "
            "of the wheel and switch wheel_ffb_rearm on.",
            e.calib.disagreed() ? "the test pushes did not agree" : "the nudges did not move it, or it was never still");
        if (e.calib.unanswered()) {
            LARECOMP_APP_WARN("[wheel] ffb: the wheel doesn't answer: no test push moved it. Check that force feedback "
                              "is on in the wheel's own software.");
        }
        switch (AfterNoDirection(e.calib.unanswered(), e.reopened, e.entries, e.retries)) {
            case Next::kReopen: {
                const int was = e.entry;
                ++e.reopened;
                e.kick = true;
                if (!Reopen(e, (was + 1) % e.entries) && !Reopen(e, was)) break;  // neither: log only, as at first
                StartCalibration(e, in.now);
                return;
            }
            case Next::kRetry:
                --e.retries;
                e.retry_at = in.now + std::chrono::seconds(30);
                break;
            case Next::kStop:
                if (e.entry != 0) Reopen(e, 0);  // none moved it: the one the steering is read from
                break;
        }
    } else {
        LARECOMP_APP_INFO("[wheel] ffb: sign {}", e.sign > 0 ? "normal" : "inverted");
        if (e.native && !e.log_only && larecomp::settings::wheel_ffb_spring.Get() == "auto") {
            const int top = (NeedsStrongNudge(e.dev_vid, e.dev_pid) ? kPushCount : kGentlePushCount) - 1;
            e.spring_percent = NudgePercent(std::min(e.calib.step() + 1, top),
                                            std::clamp(larecomp::settings::wheel_ffb_strength.Get(), 0, 100));
            StartSpringCheck(e, in.now, in.pos_raw);
            return;
        }
    }
    Arm(e, in.now);
}

}  // namespace

// ---------------------------------------------------------------------------
// Public: guest side
// ---------------------------------------------------------------------------

void GameStarted() {
    if (larecomp::settings::wheel_ffb_panic.Get()) {
        larecomp::settings::wheel_ffb_panic.Set(false);
        LARECOMP_APP_WARN("[wheel] ffb: the emergency stop (wheel_ffb_panic) was left on. It holds only for the game it was "
                          "switched on in, so it is off again");
    }
    if (!larecomp::settings::wheel_ffb.Get()) {
        LARECOMP_APP_INFO("[wheel] ffb: the wheel gets no force: force feedback is switched off (wheel_ffb)");
    }
    if (larecomp::settings::wheel_ffb_strength.Get() <= 0) {
        LARECOMP_APP_INFO("[wheel] ffb: the wheel gets no force: wheel_ffb_strength is 0");
    }
}

Report LastReport() { return g_report.load(std::memory_order_acquire); }
void NoteReleased() { SetReport(Report::kStopped); }

void PostEffect(bool update, const int32_t* words) {
    Cmd c;
    c.op = update ? Op::kUpdate : Op::kSet;
    c.generation = Q().generation.load(std::memory_order_acquire);
    std::memcpy(c.w, words, sizeof(c.w));
    c.id = c.w[0];
    Push(c);
}

void PostOperation(int32_t id, bool start) {
    Cmd c;
    c.op = start ? Op::kStart : Op::kStop;
    c.generation = Q().generation.load(std::memory_order_acquire);
    c.id = id;
    Push(c);
}

void NoteCarDriven(int pull, Clock::time_point at) {
    g_pull.store(std::clamp(pull, -100, 100), std::memory_order_relaxed);
    g_driven_ms.store(Millis(at), std::memory_order_relaxed);
}

#ifdef WHEEL_TEST_KEEPS_LOG
void TestCheckDirection(bool on) { g_test_check = on; }
int TestOutput() { return E().last_out; }
#endif

void PostReset() {
    Cmd c;
    c.op = Op::kReset;
    c.generation = Q().generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    Push(c);
}

// ---------------------------------------------------------------------------
// Public: wheel thread
// ---------------------------------------------------------------------------

void DeviceOpened(bool virtual_device, uint16_t vid, uint16_t pid, const char* steering_path) {
    Engine& e = E();
    if (g_exit_asked.load(std::memory_order_acquire)) return;  // the process is ending: no device is opened for the last moments of it
    e.mirror.clear();
    BumpGeneration(e);
    e.last_tick = {};
    e.last_pos = 0.0f;
    e.vel = 0.0f;
    e.consecutive_failures = 0;
    e.warned_unsupported = false;
    e.reported.clear();
    e.rearm_seen = larecomp::settings::wheel_ffb_rearm.Get();
    e.sign = 1;
    e.nudge_on = false;
    e.no_strength = false;
    e.retry_at = {};
    e.retries = 2;
    e.assumed = false;
    e.soft = SoftStart();
    e.runaway = Runaway();
    e.trips_seen = 0;
    e.cap = Cap();
    e.share = 0.0f;
    e.was_cut = false;
    e.off = false;
    e.unanswered = false;
    e.spring_silent = false;
    e.spring_due = false;
    e.springing = false;
    e.steering_path = steering_path ? steering_path : "";
    e.entry = 0;
    e.entries = 1;
    e.reopened = 0;
    e.kick = false;
    e.assumed = false;
    SetReport(Report::kNotStarted);
    if (!larecomp::settings::wheel_ffb.Get()) {
        e.state = State::kNoDevice;
        LARECOMP_APP_INFO("[wheel] ffb: off (wheel_ffb)");
        return;
    }
    OpenDevice(e, virtual_device, vid, pid);
    e.dev_vid = vid;
    e.dev_pid = pid;
    e.dev_virtual = virtual_device;
    e.state = State::kCalibrating;
    StartCalibration(e, Clock::now());
}

void DeviceClosing() {
    Engine& e = E();
    if (e.state != State::kNoDevice) LARECOMP_APP_INFO("[wheel] ffb: device closing, force stopped");
    CloseDevice(e);
    e.mirror.clear();
    BumpGeneration(e);
    e.state = State::kNoDevice;
    e.level = 0.0f;
}

bool StopForExit(int max_ms) {
    g_exit_asked.store(true, std::memory_order_release);  // first, so that a device that opens from now on is refused (DeviceOpened)
    if (!g_device_open.load(std::memory_order_acquire)) return true;  // no real device: there is no force to stop
    const auto until = Clock::now() + std::chrono::milliseconds(max_ms > 0 ? max_ms : 0);
    while (!g_exit_stopped.load(std::memory_order_acquire)) {
        if (Clock::now() >= until) return false;  // the wheel thread does not answer (stuck in a device call): the exit does not wait for it
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

void Tick(const TickIn& in) {
    Engine& e = E();
    if (g_exit_asked.load(std::memory_order_acquire)) {
        // StopForExit: every force off and the device released, here on the thread that owns it; nothing the game queued can start one again.
        if (e.state != State::kNoDevice || g_device_open.load(std::memory_order_acquire)) DeviceClosing();
        g_exit_stopped.store(true, std::memory_order_release);
        return;
    }
    if (e.state == State::kNoDevice) return;

    // Panic first, before anything in the queue.
    if (larecomp::settings::wheel_ffb_panic.Get() && e.state != State::kEmergency) {
        EmergencyStop(e, "wheel_ffb_panic");
    }
    if (!larecomp::settings::wheel_ffb.Get() && e.state != State::kEmergency) {
        NormalStop(e);
        e.mirror.clear();
    }

    // Drain the queue, dropping what was posted before the last stop.
    std::vector<Cmd> batch;
    {
        Queue& q = Q();
        std::lock_guard<std::mutex> l(q.m);
        batch.swap(q.items);
    }
    e.cmds_seen += uint32_t(batch.size());
    for (const Cmd& c : batch) {
        if (c.op == Op::kReset) {
            if (c.generation >= e.engine_gen) {
                e.engine_gen = c.generation;
                Apply(e, c, in.now);
            }
            continue;
        }
        if (c.generation != e.engine_gen) continue;
        // Kept up while the direction is checked too: nothing is played then, and a stop sent meanwhile must count.
        if (e.state == State::kEmergency) continue;
        Apply(e, c, in.now);
    }

    if (e.state == State::kEmergency) {
        const bool rearm = larecomp::settings::wheel_ffb_rearm.Get();
        if (rearm && !e.rearm_seen && !larecomp::settings::wheel_ffb_panic.Get() && larecomp::settings::wheel_ffb.Get()) {
            LARECOMP_APP_INFO("[wheel] ffb: re-arming");
            CloseDevice(e);
            e.reported.clear();
            OpenDevice(e, e.dev_virtual, e.dev_vid, e.dev_pid);
            e.mirror.clear();
            BumpGeneration(e);
            e.consecutive_failures = 0;
            e.off = false;
            e.cap = Cap();
            e.share = 0.0f;
            e.was_cut = false;
            e.runaway = Runaway();
            e.trips_seen = 0;
            e.soft = SoftStart();
            StartCalibration(e, in.now);
        }
        e.rearm_seen = rearm;
        return;
    }
    // wheel_ffb_sign changed (F4, the console, a file read again): a player whose wheel pushes into the turn must not
    // have to restart the game. Every force stops, and comes back softly in the new direction.
    if (larecomp::settings::wheel_ffb.Get() && std::string(larecomp::settings::wheel_ffb_sign.Get()) != e.sign_mode) {
        if (e.nudge_on) EndNudge(e);
        NormalStop(e);
        if (e.state == State::kEmergency) return;
        e.level = 0.0f;
        e.steady = 0.0f;
        e.soft = SoftStart();
        e.runaway = Runaway();
        e.trips_seen = 0;
        e.cap = Cap();
        e.share = 0.0f;
        e.was_cut = false;
        e.off = false;
        e.retries = 2;
        e.state = State::kCalibrating;
        StartCalibration(e, in.now);
        LARECOMP_APP_INFO("[wheel] ffb: wheel_ffb_sign is now {}", e.sign_mode);
        return;
    }
    if (e.state == State::kCalibrating) {
        CalibrationTick(e, in);
        return;
    }

    // Direction unknown: the player can say it, or have it checked again.
    if ((e.sign == 0 || e.assumed) && !e.off && larecomp::settings::wheel_ffb.Get()) {
        const std::string mode = larecomp::settings::wheel_ffb_sign.Get();
        const bool rearm = larecomp::settings::wheel_ffb_rearm.Get();
        const bool again = rearm && !e.rearm_seen;
        e.rearm_seen = rearm;
        const bool fixed = mode == "normal" || mode == "inverted";
        if (again || (e.no_strength && larecomp::settings::wheel_ffb_strength.Get() > 0)) {
            e.no_strength = false;
            e.retry_at = in.now;
        }
        // A check waits for a moment when a nudge may be given: until then centring and damping go on.
        const bool due = e.retry_at.time_since_epoch().count() != 0 && in.now >= e.retry_at && NudgeAllowed(in);
        if (fixed || due) {
            NormalStop(e);
            StartCalibration(e, in.now);
            return;
        }
    }

    if (e.spring_due && NudgeAllowed(in)) {
        NormalStop(e);
        StartSpringCheck(e, in.now, in.pos_raw);
        return;
    }
    // wheel_ffb_spring applies at once: whichever no longer plays centring is stopped.
    if (const bool by_wheel = UsesWheelSpring(e); by_wheel != e.by_wheel) {
        e.by_wheel = by_wheel;
        if (!by_wheel) StopConditions(e);
        if ((!e.log_only || e.dev_virtual) && !e.assumed && !(e.sign == 0 && e.unanswered)) SetReport(ReportArmed(by_wheel, e.sign));
    }

    // Heartbeat: the guest's input frames. A game that is loading or hung stops them.
    if (in.frame != e.last_frame) {
        e.last_frame = in.frame;
        e.last_frame_change = in.now;
    }
    const auto stale = std::chrono::duration_cast<std::chrono::milliseconds>(in.now - e.last_frame_change).count();
    const bool alive = stale < std::max(100, larecomp::settings::wheel_ffb_watchdog_ms.Get());
    // The self-test runs whatever the game is doing (its window may not be up yet), but never without the wheel
    // being the driver's. With force feedback switched off nothing is played, our own centring included.
    const bool on = larecomp::settings::wheel_ffb.Get();
    const bool allowed = on && (Selftesting(e) ? in.driving : (alive && in.focused && in.driving));
    if (!allowed) {
        if (!e.paused) {
            e.paused = true;
            NormalStop(e);
            LARECOMP_APP_INFO("[wheel] ffb paused ({})",
                              !on           ? "force feedback is switched off"
                              : !alive      ? "the game stopped running input frames"
                              : !in.focused ? "window not focused"
                                            : "the gamepad drives");
        }
        return;
    }
    if (e.paused) {
        e.paused = false;
        e.level = 0.0f;  // back in from zero, through the slew limiter
        e.steady = 0.0f;
        LARECOMP_APP_INFO("[wheel] ffb resumed");
    }

    // Position and speed, for the damper and for folding conditions into the constant force.
    float dt = 0.004f;
    if (e.last_tick.time_since_epoch().count() != 0) {
        dt = std::chrono::duration<float>(in.now - e.last_tick).count();
    }
    e.last_tick = in.now;
    dt = std::clamp(dt, 0.001f, 0.1f);
    const float raw_vel = (in.pos - e.last_pos) / dt;
    e.vel += (raw_vel - e.vel) * std::min(1.0f, dt / 0.03f);  // ~30 ms low-pass: position is 16-bit steps
    e.last_pos = in.pos;

    MixIn mi;
    mi.now_ms = Millis(in.now);
    mi.speed_ms = in.speed_ms;
    mi.boost = larecomp::settings::wheel_ffb_boost.Get();
    mi.centring = larecomp::settings::wheel_ffb_centering.Get();
    const int64_t driven = g_driven_ms.load(std::memory_order_relaxed);
    mi.car_driven = driven < 0 || mi.now_ms - driven < 250;  // it comes every frame
    mi.pull = g_pull.load(std::memory_order_relaxed);
    Mix mix = GatherMix(e.mirror, mi);
    if (mix.unsupported != 0 && !e.warned_unsupported) {
        e.warned_unsupported = true;
        LARECOMP_APP_INFO("[wheel] ffb: effect type {} ({}) is not played", mix.unsupported, TypeName(mix.unsupported));
    }

    // The staged self-test replaces what the game asks for.
    float strength_scale = std::clamp(larecomp::settings::wheel_ffb_strength.Get(), 0, 100) / 100.0f;
    if (Selftesting(e)) {
        const long long t = std::chrono::duration_cast<std::chrono::milliseconds>(in.now - e.selftest_start).count();
        mix = Mix{};
        const char* step = "";
        if (t < 500) {
            mix.jolt = 0.25f / strength_scale;     // a fixed 25% of full force whatever the strength cvar says
            step = "constant +25%";
        } else if (t < 1000) {
            mix.jolt = -0.25f / strength_scale;
            step = "constant -25%";
        } else if (t < 3000) {
            mix.spring = Cond{true, 1.0f, 0.5f / strength_scale, 0.0f, 6.5f};
            step = "spring (centring)";
        } else if (t < 4000) {
            mix.damper = Cond{true, 1.0f, 0.5f / strength_scale, 0.0f, 1.0f};
            step = "damper";
        } else {
            e.selftest_start = {};
            e.selftest_done = true;
            LARECOMP_APP_INFO("[wheel] ffb self-test over");
        }
        if (Selftesting(e) && in.now - e.selftest_pos_log >= std::chrono::milliseconds(50)) {
            e.selftest_pos_log = in.now;
            LARECOMP_APP_INFO("[wheel] selftest t={:4d} ms  {:<18} wheel {:+.3f}", int(t), step, in.pos_raw);
        }
    }
    e.steady = Smooth(e.steady, mix.steady, dt);

    // What can go wrong with the game's pushes: too strong too soon, and the wrong way round.
    float share = 1.0f;
    float cap = 1.0f;
    if (!Selftesting(e) && e.sign != 0) {
        const float push = std::clamp(e.steady + mix.jolt, -1.0f, 1.0f);
        // "Applied": not while the soft start still holds the pushes near nothing.
        const bool applied = e.share >= 0.25f && larecomp::settings::wheel_ffb_strength.Get() > 0;
        // A measured direction is right, so a wheel held at the stop is the driver's hands. A direction from the
        // setting or assumed may be wrong.
        const bool measured = std::string(larecomp::settings::wheel_ffb_sign.Get()) == "auto" && !e.assumed;
        const bool ran = e.runaway.Feed(Millis(in.now), push, in.pos, in.speed_ms, applied, !measured);
        if (ran && !e.was_cut && !e.off) {
            LARECOMP_APP_INFO("[wheel] ffb: the wheel is at full lock against the game's push, which is held low until "
                              "the wheel comes back");
        }
        e.was_cut = ran;
        if (e.runaway.trips() != e.trips_seen) {
            e.trips_seen = e.runaway.trips();
            // After several runaways close together the pushes of an unmeasured direction stay off.
            if (!measured && !e.off && e.runaway.Often(Millis(in.now))) {
                e.off = true;
                LARECOMP_APP_WARN("[wheel] ffb: the wheel ran to full lock against the game's push several times. The "
                                  "game's pushes are off until the wheel is opened again: check FORCE DIRECTION in the "
                                  "launcher (wheel_ffb_sign)");
                SetReport(Report::kRunaway);
            }
        }
        share = e.soft.Apply(ran ? 0.0f : push + mix.rumble, dt);  // the soft start waits out a hold
        e.share = share;
        mix.jolt *= share;
        mix.rumble *= share;
        cap = e.cap.Apply(ran, e.off, dt);
    }

    // Without the device's conditions they go into the constant force, through the measured sign.
    // e.steady keeps its full size: the share is applied here, once, and not fed back into the smoothing.
    float target = std::clamp(e.steady * share + mix.jolt, -1.0f, 1.0f);
    // A centring spring made of constant force pushes away from the middle if the direction is wrong: not on a
    // direction that was only assumed, nor once the pushes are off.
    if (!e.by_wheel && !e.assumed && !e.off) target = std::clamp(target + Fold(mix, in.pos, e.vel), -1.0f, 1.0f);

    // Slew: full scale in about 80 ms. A collision's jolt still lands; a bug's step does not.
    const float max_step = 12.5f * dt;
    e.level += std::clamp(target - e.level, -max_step, max_step);

    const int strength = std::clamp(larecomp::settings::wheel_ffb_strength.Get(), 0, 100);
    // The square waves go on top, after the limiter, which would otherwise bend them by its own rule.
    // The cap is of the wheel's full force, so it is taken before the strength.
    const float most = strength > 0 ? cap * 100.0f / strength : 0.0f;
    const float level = std::clamp(std::clamp(e.level + mix.rumble, -1.0f, 1.0f), -most, most);
    const int out = ConstantOut(level, strength, e.sign, kFull);
    e.last_out = out;
    float peak = std::fabs(e.sign != 0 ? level * (strength / 100.0f) : 0.0f);
    if (e.by_wheel) {
        peak = std::max(peak, std::max(mix.spring.on ? mix.spring.sat * strength / 100.0f : 0.0f,
                                       mix.damper.on ? mix.damper.sat * strength / 100.0f : 0.0f));
    }
    e.peak_out = std::max(e.peak_out, peak);

    if (in.now - e.last_summary > std::chrono::seconds(10)) {
        if (e.last_summary.time_since_epoch().count() != 0) {
            int running = 0;
            for (const auto& kv : e.mirror) running += kv.second.started ? 1 : 0;
            std::string playing = "n/a";
#ifdef _WIN32
            if (!e.log_only) {
                auto st = [&](IDirectInputEffect* fx) {
                    DWORD flags = 0;
                    if (!fx || FAILED(fx->GetEffectStatus(&flags))) return "?";
                    return (flags & DIEGES_PLAYING) ? "playing" : "stopped";
                };
                playing = std::string("constant ") + st(g_di.effect) + ", spring " + st(g_di.spring) + ", damper " +
                          st(g_di.damper) + "; reports " + FfState(g_di.dev);
            }
#endif
            LARECOMP_APP_INFO("[wheel] ffb summary (10 s): {} game commands, {} effects known / {} running, peak force "
                              "{:.0f}% of the wheel's full force (strength {}%, centring {}% by the {}), speed {:.1f} m/s, "
                              "device: {}",
                              e.cmds_seen, e.mirror.size(), running, 100.0f * e.peak_out, strength,
                              std::clamp(larecomp::settings::wheel_ffb_centering.Get(), 0, 100),
                              e.by_wheel ? "wheel" : "game", in.speed_ms, playing);
        }
        e.last_summary = in.now;
        e.peak_out = 0.0f;
        e.cmds_seen = 0;
    }

    if (Trace() && in.now - e.last_status > std::chrono::milliseconds(500)) {
        e.last_status = in.now;
        int running = 0;
        int constant = 0;
        for (const auto& kv : e.mirror) {
            running += kv.second.started ? 1 : 0;
            if (kv.second.started && kv.second.w[1] == 1) constant += kv.second.w[11];
        }
        LARECOMP_APP_INFO("[wheel] ffb status: {} effects known, {} running, pos {:+.2f}, speed {:+.2f}, "
                          "game constant {:+d}, target {:+.3f}, level {:+.3f}", e.mirror.size(), running,
                          in.pos, e.vel, constant, target, e.level);
    }

    // The conditions: a few times a second, when they change.
    if (e.by_wheel) SendConditions(e, mix, strength / 100.0f, in.now, false);

    // The constant force: at most ~125 Hz, and only when it changes enough to matter (or a periodic effect runs).
    const auto since_send = std::chrono::duration_cast<std::chrono::milliseconds>(in.now - e.last_send).count();
    if (since_send >= 8 && (std::abs(out - e.last_sent) > kFull / 200 || (mix.periodic && out != e.last_sent) ||
                            (out == 0 && e.last_sent != 0))) {
        SendLevel(e, out, in.now);
        e.last_send = in.now;
    }
}

}  // namespace larecomp::wheel::ffb

#endif  // REXGLUE_HAS_XEO3_TARGET

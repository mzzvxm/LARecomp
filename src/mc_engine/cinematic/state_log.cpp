#ifndef REXGLUE_HAS_XEO3_TARGET
//
// The trailer toolkit's per-update state log on the game thread.
// state_log_core.h defines the format and queue. state_log.h declares the capture interface.
// The scene supplies its car registry through RegisterCarSource. The game thread uses a bounded queue
// to hand records to the writer thread.
//
// Cvar (live, debug-only):
//   mcla_state_log   a .csv file, or a folder that gets state.csv; empty: off (a scene's `statelog on` can still ask).
//
// What a row reads, all on the game thread at Patch_DeltaTimePre (every address is the experiment's, from the generated code and the
// notes of the repo; CHECK where no run has shown it in this build):
//   the engine timer 0x827D7500: +0x08 scaled step, +0x10 mode timer, +0x14 total, +0x18 game time, +0x2C update counter, +0x54 time
//     scale, +0x58 unscaled step
//   the generator 0x82860890 (sub_822C8618, multiplier 0x5CDCFAA7), the hour and the weather index (time_of_day.h)
//   the player's racer (player manager 0x82874374, the same two getters as scene_runtime.cpp): racer+48 -> entity, entity+28 ->
//     matrix block, 16 floats from +16 (right, up, back, position), entity+8 -> physics object, its speed at +224 (m/s: E1b's
//     placed car read 2.4e-4 at rest)
//   the camera block the game publishes after its camera tick: camera owner 0x8286D804, 16 floats from +4272 (camera_trace.cpp).
//     The log records the game's published camera block.
//   pause 0x828CCEA0 (+4 paused, +10 run one frame), free roam live (0x82836A28 == 1, 0x8288D000 == 0, 0x8286CF54 == 0)
//
//
//

#include "state_log.h"
#include "settings/immortal.h"

#include "settings/larecomp_settings.h"
#include <rex/ppc/context.h>
#include <rex/ppc/call.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/function_dispatcher.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#else
#include <sys/uio.h>
#include <unistd.h>
#if defined(__APPLE__)
#include "os/process_vm_readv_macos.h"
#endif

#include <cerrno>
#endif

#include "mc_engine/gameplay/time_of_day.h"
#include "capture_mode.h"
#include "cars.h"
#include "mapped_cache.h"
#include "larecomp_log.h"
#include "scene_runtime.h"
#include "scene_seed.h"
#include "state_log_core.h"
#include "larecomp_guest.h"

namespace mc::cinematic::statelog {

namespace {

// ---------------------------------------------------------------- guest addresses
constexpr uint32_t kClock = 0x827D7500;             // the engine timer object (the only instance)
constexpr uint32_t kClockDt = kClock + 0x08;        // the step the game takes, after the time scale (float)
constexpr uint32_t kClockModeTimer = kClock + 0x10;  // seconds since the mode loaded (float)
constexpr uint32_t kClockTotal = kClock + 0x14;     // total time (float)
constexpr uint32_t kClockGame = kClock + 0x18;      // game time (float)
constexpr uint32_t kClockFrame = kClock + 0x2C;     // the engine's own update counter (u32)
constexpr uint32_t kClockScale = kClock + 0x54;     // time scale (float)
constexpr uint32_t kClockDtUnscaled = kClock + 0x58;  // the step before the time scale (float)
constexpr uint32_t kPauseStatePtr = 0x828CCEA0;     // +4 paused, +10 run one frame
constexpr uint32_t kLeftTitle = 0x82836A28;
constexpr uint32_t kGameState = 0x8288D000;
constexpr uint32_t kCityPending = 0x8286CF54;
constexpr uint32_t kAmbientMgrPtr = 0x8286D8E4;
constexpr uint32_t kAmbientPoolAt = 12;
constexpr uint32_t kAmbientDescriptorBytes = 52;
constexpr uint32_t kAmbientLiveHeadAt = 8;
constexpr uint32_t kAmbientObjectPositionAt = 128 + 48;
constexpr uint32_t kAmbientClassCount = 3;
constexpr uint32_t kWorldPositionCap = 512;
constexpr uint32_t kPlayerMgrPtr = 0x82874374;
constexpr uint32_t kPlayerValidFn = 0x821E80F8;     // (playerMgr, index) -> bool
constexpr uint32_t kPlayerRacerFn = 0x822A3998;     // (playerMgr, index) -> racer
constexpr uint32_t kPlayerSweep = 4;
constexpr uint32_t kProfileRoot = 0x8288E5AC;
constexpr uint32_t kNetSession = 0x8286D800;
constexpr uint32_t kLocalGamersAt = 4284;
constexpr uint32_t kLocalGamerBytes = 10832;
constexpr uint32_t kRacerGamerAt = 1220;
constexpr uint32_t kGamerPresentAt = 279;
constexpr uint32_t kRacerEntityAt = 48;             // racer -> entity
constexpr uint32_t kEntityMatrixAt = 28;            // entity -> matrix block; the live matrix is at +16 of it
constexpr uint32_t kEntityPhysAt = 8;               // entity -> the vehicle's physics object
constexpr uint32_t kPhysSpeedAt = 224;              // its speed (Racer_GetSpeed, sub_822AE468)
constexpr uint32_t kPhysSteerAt = 132;              // vehicle steering input
constexpr uint32_t kVhsmGlobal = 0x8286D804;        // camera publish block owner
constexpr uint32_t kPublishedCamera = 4272;         // + right, up, forward, position rows (camera_trace.cpp)

// ---------------------------------------------------------------- guest memory, fault-proof (a stale pointer costs a row, not the run)
uint8_t* Membase() {
    auto* rt = REX_RUNTIME();
    return rt ? rt->GetMembase().GetBase() : nullptr;
}

// No C++ objects with destructors in here: a function that carries __try cannot unwind them.
bool SafeCopy(uint32_t ea, void* dst, uint32_t bytes) {
    uint8_t* base = Membase();
    if (!base || ea < 0x10000u || uint64_t(ea) + bytes > 0x100000000ull) return false;
#if defined(_WIN32)
    __try {
        std::memcpy(dst, base + ea, bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    // No structured exceptions: process_vm_readv on this very process answers an unmapped or PROT_NONE page (guest memory
    // that is reserved and not committed) with EFAULT, where memcpy would fault the game.
    iovec local{dst, bytes};
    iovec remote{base + ea, bytes};
    const ssize_t n = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    if (n == static_cast<ssize_t>(bytes)) return true;
    if (n < 0 && (errno == ENOSYS || errno == EPERM)) {  // the call is not allowed here: read as before
        std::memcpy(dst, base + ea, bytes);
        return true;
    }
    return false;
#endif
}

uint32_t Swap32(uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

bool ReadU32(uint32_t ea, uint32_t* v) {
    uint32_t raw = 0;
    if (!SafeCopy(ea, &raw, 4)) return false;
    *v = Swap32(raw);
    return true;
}

uint32_t U32Or0(uint32_t ea) {
    uint32_t v = 0;
    return ReadU32(ea, &v) ? v : 0;
}

float F32Or0(uint32_t ea) {
    uint32_t v = 0;
    if (!ReadU32(ea, &v)) return 0.0f;
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

bool ReadFloats(uint32_t ea, float* out, int n) {
    uint32_t raw[64];
    if (n < 1 || n > 64 || !SafeCopy(ea, raw, uint32_t(n) * 4)) return false;
    for (int i = 0; i < n; ++i) {
        const uint32_t v = Swap32(raw[i]);
        std::memcpy(out + i, &v, 4);
    }
    return true;
}

bool ReadByte(uint32_t ea, uint8_t* b) {
    return SafeCopy(ea, b, 1);
}

uint32_t HeapPointer(uint32_t at) {
    const uint32_t ptr = U32Or0(at);
    return ptr >= 0x40000000u && ptr < 0xBFFF0000u && (ptr & 3u) == 0 ? ptr : 0;
}

uint32_t ScriptPointer(uint32_t ptr, uint32_t span) {
    // Script objects can use other guest allocations than the config manager's heap.
    // SafeCopy checks readability at each hop. Check alignment and overflow before adding offsets.
    return ptr >= 0x10000u && (ptr & 3u) == 0 && uint64_t(ptr) + span <= 0x100000000ull ? ptr : 0;
}

GeneratorSample ReadGenerator(uint32_t at, bool has_cache) {
    GeneratorSample result;
    uint32_t words[2];
    if (!SafeCopy(at, words, sizeof words)) return result;
    result.lo = Swap32(words[0]);
    result.hi = Swap32(words[1]);
    uint8_t cached;
    if (has_cache && ReadByte(at + 8, &cached)) {
        result.cached = cached;
        uint32_t bits;
        if (cached && ReadU32(at + 12, &bits)) result.cache_bits = bits;
    }
    return result;
}

void ReadScriptGenerators(ScriptGenerators& out) {
    // The current scrThread pointer is set only during dispatch. The slot table
    // retains the active threads and their generator state between updates.
    uint8_t count[2];
    if (!SafeCopy(seed::kScriptTable + 4, count, sizeof count)) return;
    const unsigned slots = unsigned(count[0]) * 256 + count[1];
    const uint32_t table = U32Or0(seed::kScriptTable);
    if (!slots || !table) return;
    thread_local std::vector<uint32_t> threads;
    threads.resize(slots);
    if (!SafeCopy(table, threads.data(), slots * uint32_t(sizeof(uint32_t)))) return;
    for (unsigned slot = 0; slot < slots; ++slot) {
        const uint32_t thread = ScriptPointer(Swap32(threads[slot]), seed::kScriptVmAt + 4);
        if (!thread || !U32Or0(thread + seed::kScriptThreadIdAt)) continue;
        const uint32_t vm = ScriptPointer(U32Or0(thread + seed::kScriptVmAt), seed::kScriptGeneratorPtrAt + 4);
        if (!vm) continue;
        out.Add(slot, ReadGenerator(ScriptPointer(U32Or0(vm + seed::kScriptGeneratorPtrAt), 16), true));
    }
}

PPCFunc* GuestFn(uint32_t addr) {
    auto* rt = REX_RUNTIME();
    if (!rt) return nullptr;
    return rt->FindFunction(addr).value_or(nullptr);
}

// The local player's racer (the same two getters scene_runtime.cpp and cars.cpp call), or 0.
uint32_t PlayerRacer() {
    const uint32_t mgr = U32Or0(kPlayerMgrPtr);
    PPCFunc* valid_fn = GuestFn(kPlayerValidFn);
    PPCFunc* racer_fn = GuestFn(kPlayerRacerFn);
    if (!mgr || !valid_fn || !racer_fn) return 0;
    for (uint32_t i = 0; i < kPlayerSweep; ++i) {
        if (!(larecomp::guest::Call<uint32_t>(valid_fn, mgr, i) & 0xFF)) continue;
        if (const uint32_t r = larecomp::guest::Call<uint32_t>(racer_fn, mgr, i)) return r;
    }
    return 0;
}

uint32_t LocalGamer() {
    uint32_t p = ScriptPointer(U32Or0(kProfileRoot), 4);
    if (!p) return 0;
    p = ScriptPointer(U32Or0(p), 4);
    if (!p) return 0;
    p = ScriptPointer(U32Or0(p), 8);
    if (!p) return 0;
    const uint32_t index = U32Or0(p + 4);
    const uint32_t session = ScriptPointer(U32Or0(kNetSession), kLocalGamersAt + 4);
    if (!session || index > 3) return 0;
    const uint32_t gamers = ScriptPointer(U32Or0(session + kLocalGamersAt), 4 * kLocalGamerBytes);
    return gamers ? gamers + index * kLocalGamerBytes : 0;
}

void ReadPeers(Sample& sample) {
    const uint32_t local = LocalGamer();
    const uint32_t mgr = U32Or0(kPlayerMgrPtr);
    PPCFunc* valid = GuestFn(kPlayerValidFn);
    PPCFunc* racer_fn = GuestFn(kPlayerRacerFn);
    if (!local || !mgr || !valid || !racer_fn) return;
    for (uint32_t slot = 0; slot < kMaxPlayerSlots; ++slot) {
        if (!(larecomp::guest::Call<uint32_t>(valid, mgr, slot) & 0xFF)) continue;
        const uint32_t racer = ScriptPointer(larecomp::guest::Call<uint32_t>(racer_fn, mgr, slot), kRacerGamerAt + 4);
        if (!racer) continue;
        const uint32_t gamer = ScriptPointer(U32Or0(racer + kRacerGamerAt), kGamerPresentAt + 1);
        uint8_t present = 0;
        if (!gamer || gamer == local || !ReadByte(gamer + kGamerPresentAt, &present) || !present) continue;
        const uint32_t entity = ScriptPointer(U32Or0(racer + kRacerEntityAt), kEntityMatrixAt + 4);
        if (!entity) continue;
        const uint32_t matrix = ScriptPointer(U32Or0(entity + kEntityMatrixAt), 16 + 4 * kMatrixWords);
        float words[kMatrixWords];
        if (!matrix || !ReadFloats(matrix + 16, words, kMatrixWords) || !PeerPoseFromMatrix(words, &sample.peer[slot])) continue;
        const uint32_t phys = ScriptPointer(U32Or0(entity + kEntityPhysAt), kPhysSpeedAt + 4);
        float speed;
        if (phys && ReadFloats(phys + kPhysSpeedAt, &speed, 1) && std::isfinite(speed)) sample.peer[slot].speed = speed;
    }
}

// The game's ambient manager has live lists for moving cars, parked cars and pedestrians. The
// traffic probe reads their update matrices at the same offset for each class. Each row gets a
// bounded snapshot; the worker may change a list concurrently, so every pointer hop is checked.
void ReadWorldPositions(Sample& sample) {
    const uint32_t manager = ScriptPointer(U32Or0(kAmbientMgrPtr), kAmbientPoolAt + 4);
    if (!manager) return;
    const uint32_t pool = ScriptPointer(U32Or0(manager + kAmbientPoolAt), kAmbientClassCount * kAmbientDescriptorBytes);
    if (!pool) return;

    auto read_class = [&](uint32_t cls, std::vector<WorldPositionSample>& out) {
        const uint32_t descriptor = pool + cls * kAmbientDescriptorBytes;
        uint32_t node = ScriptPointer(U32Or0(descriptor + kAmbientLiveHeadAt), 12);
        for (uint32_t n = 0; node && n < kWorldPositionCap; ++n) {
            const uint32_t object = ScriptPointer(U32Or0(node), kAmbientObjectPositionAt + 12);
            if (object) {
                float position[3]{};
                if (ReadFloats(object + kAmbientObjectPositionAt, position, 3) &&
                    std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]) &&
                    std::fabs(position[0]) < 1.0e7f && std::fabs(position[1]) < 1.0e7f && std::fabs(position[2]) < 1.0e7f) {
                    out.push_back({object, position[0], position[1], position[2]});
                }
            }
            node = ScriptPointer(U32Or0(node + 4), 12);
        }
    };

    read_class(0, sample.traffic_positions);
    read_class(1, sample.traffic_positions);
    read_class(2, sample.pedestrian_positions);
}

// ---------------------------------------------------------------- the log's state

std::string Stamp() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char b[32];
    std::strftime(b, sizeof b, "%Y%m%d-%H%M%S", &tm);
    return b;
}

double FixedStepFps() {
    // The fixed step is capture mode's (mcla_fixed_step_fps); this file does not depend on it being in the build.
    if (!larecomp::cvar::GetFlagInfo("mcla_fixed_step_fps")) return 0.0;
    return std::atof(larecomp::cvar::GetFlagByName("mcla_fixed_step_fps").c_str());
}

struct State {
    std::unique_ptr<LogWriter> writer;
    std::string open_key;      // what the open log was opened for: "cvar:<value>" or "scene:<serial>"
    std::string path;          // its file
    uint64_t tick = 0;         // updates since it opened
    uint64_t skipped = 0;      // ... of which had no player car
    Chain chain;
    uint32_t lost_pending = 0;  // rows the queue refused since the last row it took
    uint64_t first_row_tick = 0;
    bool logged_first_drop = false;
    std::chrono::steady_clock::time_point t0;
    std::string mark;           // a mark that came due since the last row

    // what the scene asks for
    bool scene_wants = false;
    uint32_t scene_serial = 0;
    std::string scene_name;
    std::string scene_dir;
    std::string take_dir;
    const CarSource* cars = nullptr;
};
State& g = larecomp::Leak<State>();
std::mutex g_path_mutex;  // CurrentLogPath() may be asked from another thread

void CloseLog(const char* why) {
    if (!g.writer || !g.writer->IsOpen()) return;
    const uint64_t written = g.writer->written();
    const uint64_t dropped = g.writer->dropped();
    g.writer->Close(g.tick);
    LARECOMP_APP_INFO("[statelog] closed ({}): {} ({} updates, {} rows written, {} dropped, {} without a player car)", why, g.path, g.tick,
                      written, dropped, g.skipped);
    g.open_key.clear();
    {
        std::lock_guard<std::mutex> lock(g_path_mutex);
        g.path.clear();
    }
}

void OpenLog(const std::string& key, const std::string& cvar_value) {
    const bool explicit_file = !cvar_value.empty() && CsvPathFor(cvar_value) == cvar_value;
    std::string path = ResolveLogPath(cvar_value, g.scene_dir, g.take_dir, g.scene_name, Stamp());
    if (!explicit_file) {
        path = FirstFreePath(path, [](const std::string& p) {
            std::error_code ec;
            return std::filesystem::exists(std::filesystem::path(std::u8string(p.begin(), p.end())), ec);
        });
    }
    if (!g.writer) g.writer = std::make_unique<LogWriter>();
    const std::string head = PreambleLine(g.scene_name, FixedStepFps(), Stamp()) + ColumnLine() + "\n";
    if (!g.writer->Open(path, head)) {
        LARECOMP_APP_ERROR("[statelog] cannot open {}", path);
        g.open_key = "failed:" + key;  // do not try again every update; a change of what is asked tries again
        return;
    }
    g.open_key = key;
    {
        std::lock_guard<std::mutex> lock(g_path_mutex);
        g.path = path;
    }
    g.tick = 0;
    g.skipped = 0;
    g.chain = Chain{};
    g.lost_pending = 0;
    g.logged_first_drop = false;
    g.mark.clear();
    g.t0 = std::chrono::steady_clock::now();
    LARECOMP_APP_INFO("[statelog] open: {} ({} columns{})", path, ColumnNames().size(),
                      g.scene_wants && cvar_value.empty() ? ", asked for by the scene" : ", asked for by mcla_state_log");
}

// Opens, keeps, switches or closes the log so that it is what is asked for now. Cheap when nothing changed.
void Reconcile() {
    const std::string& cvar = larecomp::settings::mcla_state_log.Get();
    std::string want_key;
    if (!cvar.empty()) want_key = "cvar:" + cvar;
    else if (g.scene_wants) want_key = "scene:" + std::to_string(g.scene_serial);
    if (want_key.empty()) {
        if (!g.open_key.empty()) CloseLog("not asked for any more");
        return;
    }
    const bool is_open = g.writer && g.writer->IsOpen();
    if (g.open_key == want_key && is_open) return;
    if (g.open_key == "failed:" + want_key) return;
    if (is_open) CloseLog(g.open_key.rfind("cvar:", 0) == 0 && cvar.empty() ? "mcla_state_log was cleared" : "another log was asked for");
    OpenLog(want_key, cvar);
}

// ---------------------------------------------------------------- one row

void Gather(Sample& m) {
    m.scene_state = static_cast<int>(CurrentSceneState());
    m.scene_t = (CurrentSceneState() == SceneState::kRunning || CurrentSceneState() == SceneState::kFinished) ? SceneTime() : -1.0;
    m.dt = F32Or0(kClockDt);
    m.dt_unscaled = F32Or0(kClockDtUnscaled);
    m.time_scale = F32Or0(kClockScale);
    m.clock_total = F32Or0(kClockTotal);
    m.clock_game = F32Or0(kClockGame);
    m.mode_timer = F32Or0(kClockModeTimer);
    m.frame_ctr = U32Or0(kClockFrame);
    m.capture_update = UpdateCount();
    m.sim = ReadGenerator(seed::kSimGenerator, true);
    m.rng = m.sim.lo.value_or(0);
    m.visual = ReadGenerator(seed::kVisualGenerator, true);
    if (const auto owner = HeapPointer(seed::kConfigOwnerPtr)) {
        m.config = ReadGenerator(owner + seed::kConfigGeneratorAt, false);
    }
    ReadScriptGenerators(m.script);
    m.hour = TimeOfDay_GetHour();
    m.weather = Weather_GetIndex();
    m.scene_pause_owned = SceneWorldPauseOwned() ? 1 : 0;
    {
        const uint32_t p = U32Or0(kPauseStatePtr);
        uint8_t a = 0, b = 0;
        if (p) {
            ReadByte(p + 4, &a);
            ReadByte(p + 10, &b);
        }
        m.paused = (a != 0 && b == 0) ? 1 : 0;
    }
    m.live = (U32Or0(kLeftTitle) == 1 && U32Or0(kGameState) == 0 && U32Or0(kCityPending) == 0) ? 1 : 0;
    ReadWorldPositions(m);
    ReadPeers(m);
    // the player: the racer's entity's world matrix
    if (const uint32_t racer = PlayerRacer()) {
        const uint32_t entity = U32Or0(racer + kRacerEntityAt);
        const uint32_t mtx = entity ? U32Or0(entity + kEntityMatrixAt) : 0;
        if (mtx && ReadFloats(mtx + 16, m.p_m, kMatrixWords)) {
            m.p_ok = true;
            const uint32_t phys = U32Or0(entity + kEntityPhysAt);
            m.p_speed = phys ? F32Or0(phys + kPhysSpeedAt) : 0.0f;
            m.p_steer = phys ? F32Or0(phys + kPhysSteerAt) : 0.0f;
            m.p_wheels = SampleCarWheels(entity, m.p_m);
        }
    }
    // the camera block the game publishes after its camera tick
    const uint32_t vhsm = U32Or0(kVhsmGlobal);
    if (vhsm && ReadFloats(vhsm + kPublishedCamera, m.cam, kMatrixWords)) m.cam_ok = true;
    // the scene's cars
    if (g.cars && g.cars->count && g.cars->get) {
        const size_t n = g.cars->count();
        m.n_cars = static_cast<int>(n);
        for (size_t i = 0; i < n && i < static_cast<size_t>(kMaxCars); ++i) {
            CarSample& c = m.car[i];
            char id[kIdChars + 1] = {};
            float mat[kMatrixWords] = {};
            c.ok = g.cars->get(i, id, sizeof id, mat, c.wheels);
            std::memcpy(c.id, id, sizeof c.id);
            c.id[kIdChars] = '\0';
            if (c.ok) std::memcpy(c.m, mat, sizeof c.m);
        }
    }
}

}  // namespace

// ---------------------------------------------------------------- the public side

void Tick() {
    // Cheap exit: nothing asked for and nothing open.
    if (larecomp::settings::mcla_state_log.Get().empty() && !g.scene_wants && g.open_key.empty()) return;
    Reconcile();
    if (!g.writer || !g.writer->IsOpen()) return;

    Sample m;
    m.tick = g.tick++;
    const auto now = std::chrono::steady_clock::now();
    m.wall_ms = std::chrono::duration<double, std::milli>(now - g.t0).count();
    m.steady_us = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    m.mark = std::move(g.mark);
    g.mark.clear();
    {
        mapping::ScopedRow row;
        Gather(m);
    }
    if (!m.p_ok) {  // a menu, a loading screen, the garage: no car on the road, no row
        ++g.skipped;
        if (!m.mark.empty()) g.mark = std::move(m.mark);  // the mark waits for the first row that exists
        return;
    }
    m.lost = g.lost_pending;
    if (g.writer->Push(RowText(m, &g.chain))) {
        g.lost_pending = 0;
    } else {
        ++g.lost_pending;
        if (!g.logged_first_drop) {
            g.logged_first_drop = true;
            LARECOMP_APP_WARN("[statelog] the writer is behind: a row was dropped (tick {}); the next row's `lost` column says how many", m.tick);
        }
    }
}

void SceneBegin(const Scene& scene) {
    g.scene_wants = scene.statelog;
    g.scene_name = scene.name;
    g.scene_dir = scene.statelog_dir;
    ++g.scene_serial;  // a scene that starts again is a new take: a new file
    Reconcile();
}

void SceneEnd() {
    g.scene_wants = false;
    Reconcile();
}

void NoteMark(const std::string& name) {
    if (!Active()) return;
    g.mark = g.mark.empty() ? name : g.mark + ";" + name;
}

void SetTakeFolder(const std::string& folder) {
    g.take_dir = folder;
}

bool RegisterCarSource(const CarSource* source) {
    if (!source || !source->count || !source->get) return false;
    g.cars = source;
    return true;
}

bool Active() {
    return g.writer && g.writer->IsOpen();
}

void CloseForExit() {
    CloseLog("the game is ending");
}

std::string CurrentLogPath() {
    std::lock_guard<std::mutex> lock(g_path_mutex);
    return g.path;
}

}  // namespace mc::cinematic::statelog

#else  // REXGLUE_HAS_XEO3_TARGET

#include "state_log.h"

namespace mc::cinematic::statelog {
void Tick() {}
void SceneBegin(const Scene&) {}
void SceneEnd() {}
void NoteMark(const std::string&) {}
void SetTakeFolder(const std::string&) {}
bool RegisterCarSource(const CarSource*) { return false; }
bool Active() { return false; }
void CloseForExit() {}
std::string CurrentLogPath() { return {}; }
}  // namespace mc::cinematic::statelog

#endif  // REXGLUE_HAS_XEO3_TARGET

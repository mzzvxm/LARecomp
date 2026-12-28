// mcla_traffic_trace: one line per frame with where the nearest traffic cars are, for measuring whether they move
// evenly. It only reads the game.
//
//   [tt] U  after the hand-over (update thread, the render thread is idle): the update's number, the time in
//           microseconds, the clock's step (+8) and measured step (+0x5C) in ms, the render copy the next draw reads,
//           the published camera (position, forward), the player car, the traffic update's calls since the last line
//           with its step, and for each of the nearest cars: the address, the flag byte, the position of the
//           simulation matrix (car+128) and of both render copies (car+256, car+320).
//   [tt] D  render thread, the first item draw of one of those cars after that hand-over: the position in the copy
//           the draw reads.
//
// mcla_traffic_trace_jitter_ms adds a random wait of up to that many milliseconds to every update, so frames are
// uneven on a machine that would otherwise hold its limit.

#include "traffic_trace.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "settings/larecomp_settings.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_826D75D8);  // the ambient manager's update
REX_EXTERN(__imp__rex_sub_821B4DE0);  // model skinning: applies a transform matrix

namespace {

constexpr uint32_t kAmbientMgrPtr = 0x8286D8E4;
constexpr uint32_t kPublishedCameraOwner = 0x8286D804;
constexpr uint32_t kVehicleList = 0x82874374;
constexpr uint32_t kRenderIndex = 0x827E5640;
constexpr uint32_t kGameClock = 0x827D7500;
constexpr int kCars = 8;
constexpr double kNearMetres = 150.0;

bool Tracing() { return larecomp::settings::mcla_traffic_trace.Get(); }

bool Plausible(uint32_t p) { return p >= 0x10000u && p < 0xE0000000u; }

std::atomic<uint32_t> g_watch[kCars];
std::atomic<uint32_t> g_seq{0};
std::atomic<uint32_t> g_drawn[kCars];  // the sequence a car was last noted at

std::atomic<uint32_t> g_calls{0};
std::atomic<uint32_t> g_call_step_us{0};

std::atomic<uint32_t> g_watch_model[kCars];
std::atomic<uint32_t> g_watch_seq[kCars];

void Position(const uint8_t* base, uint32_t matrix, float (&out)[3]) {
    for (uint32_t i = 0; i < 3; ++i) out[i] = ReadGuestF32(base, matrix + 48 + 4 * i);
}

void Matrix12(const uint8_t* base, uint32_t matrix, float (&out)[12]) {
    for (uint32_t row = 0; row < 4; ++row)
        for (uint32_t i = 0; i < 3; ++i) out[row * 3 + i] = ReadGuestF32(base, matrix + 16 * row + 4 * i);
}

void Floats(const uint8_t* base, uint32_t address, int count, float* out) {
    for (int i = 0; i < count; ++i) out[i] = ReadGuestF32(base, address + 4 * i);
}

bool PlayerPosition(const uint8_t* base, uint32_t r13, float (&out)[3]) {
    const uint32_t list = ReadGuestU32(base, kVehicleList);
    if (!list) return false;
    const uint32_t block = r13 ? ReadGuestU32(base, r13) : 0;
    const bool second = block && base[block + 72] != 0;
    if (static_cast<int32_t>(ReadGuestU32(base, list + (second ? 260 : 132))) <= 0) return false;
    const uint32_t item = ReadGuestU32(base, list + (second ? 136 : 8));
    const uint32_t entity = item ? ReadGuestU32(base, item + 48) : 0;
    const uint32_t matrix = entity ? ReadGuestU32(base, entity + 28) : 0;
    if (!matrix) return false;
    Position(base, matrix + 16, out);
    return true;
}

// The traffic items seen drawing, by car, so the trace can also log a car's drawn position from the update thread, which is how it
// shows when the game writes that position and which update's it is.
std::atomic<uint32_t> g_item_car[512];
std::atomic<uint32_t> g_item[512];
uint32_t ItemSlot(uint32_t car) { return (car >> 4) & 511u; }

void Roots(const uint8_t* base, char where, uint32_t car, uint32_t item) {
    const uint32_t blocks = ReadGuestU32(base, item + 24);
    if (!Plausible(blocks) || ReadGuestU32(base, item + 16) != car) return;
    float root[2][3] = {}, sim[3];
    for (uint32_t b = 0; b < 2; ++b) {
        const uint32_t block = ReadGuestU32(base, blocks + 8 + 4 * b);
        if (!Plausible(block)) return;
        for (uint32_t i = 0; i < 3; ++i) root[b][i] = ReadGuestF32(base, block + 16 + 4 * i);
    }
    Position(base, car + 128, sim);
    char text[320];
    std::snprintf(text, sizeof(text), "%c %u %08X %u %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f", where,
                  g_seq.load(std::memory_order_relaxed), car, ReadGuestU32(base, kRenderIndex), root[0][0], root[0][1],
                  root[0][2], root[1][0], root[1][1], root[1][2], sim[0], sim[1], sim[2]);
    LARECOMP_APP_INFO("[tt] R {}", static_cast<const char*>(text));
}

void WatchedRoots(const uint8_t* base, char where) {
    for (int i = 0; i < 4; ++i) {
        const uint32_t car = g_watch[i].load(std::memory_order_relaxed);
        if (car && g_item_car[ItemSlot(car)].load(std::memory_order_relaxed) == car)
            Roots(base, where, car, g_item[ItemSlot(car)].load(std::memory_order_relaxed));
    }
}

}  // namespace

namespace mc::traffic_trace {

void NoteWorld(const uint8_t* base, uint32_t item) {
    if (!Tracing() || !Plausible(item)) return;
    const uint32_t car = ReadGuestU32(base, item + 16);
    for (int i = 0; i < 4; ++i) {
        if (car && g_watch[i].load(std::memory_order_relaxed) == car) Roots(base, 'W', car, item);
    }
}

void Jitter() {
    const int most = larecomp::settings::mcla_traffic_trace_jitter_ms.Get();
    if (most <= 0) return;
    static uint32_t seed = 0x9E3779B9u;
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    std::this_thread::sleep_for(std::chrono::microseconds(seed % (uint32_t(most) * 1000u + 1u)));
}

void OnHandOver(const uint8_t* base, uint32_t r13) {
    if (!Tracing()) return;
    const uint32_t seq = g_seq.load(std::memory_order_relaxed) + 1;
    const uint32_t mgr = ReadGuestU32(base, kAmbientMgrPtr);
    float player[3] = {};
    if (!Plausible(mgr) || !PlayerPosition(base, r13, player)) return;
    float cam[3] = {}, fwd[3] = {};
    const uint32_t owner = ReadGuestU32(base, kPublishedCameraOwner);
    if (owner) {
        Position(base, owner + 4272, cam);
        for (uint32_t i = 0; i < 3; ++i) fwd[i] = ReadGuestF32(base, owner + 4272 + 32 + 4 * i);
    }
    const float* eye = owner ? cam : player;

    struct Near {
        uint32_t car = 0;
        float d = 0;
    };
    Near near[kCars];
    int count = 0;
    const uint32_t pool = ReadGuestU32(base, mgr + 12);  // class 0: the cars
    uint32_t node = Plausible(pool) ? ReadGuestU32(base, pool + 8) : 0;
    for (int walked = 0; Plausible(node) && walked < 400; ++walked, node = ReadGuestU32(base, node + 4)) {
        const uint32_t car = ReadGuestU32(base, node);
        if (!Plausible(car)) continue;
        float at[3];
        Position(base, car + 128, at);
        const float d = std::hypot(at[0] - eye[0], at[2] - eye[2]);
        if (!(d < kNearMetres)) continue;
        if (count < kCars) {
            near[count++] = {car, d};
        } else {
            int far = 0;
            for (int i = 1; i < kCars; ++i)
                if (near[i].d > near[far].d) far = i;
            if (d < near[far].d) near[far] = {car, d};
        }
    }

    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
    char text[2048];
    int n = std::snprintf(text, sizeof(text), "%u %lld %.4f %.4f %u C %.4f %.4f %.4f %.5f %.5f %.5f P %.4f %.4f %.4f A %u %.4f",
                          seq, static_cast<long long>(us), ReadGuestF32(base, kGameClock + 8) * 1000.0,
                          ReadGuestF32(base, kGameClock + 0x5C) * 1000.0, ReadGuestU32(base, kRenderIndex), cam[0],
                          cam[1], cam[2], fwd[0], fwd[1], fwd[2], player[0], player[1], player[2],
                          g_calls.exchange(0, std::memory_order_relaxed),
                          g_call_step_us.load(std::memory_order_relaxed) / 1000.0);
    for (int i = 0; i < kCars; ++i) {
        const uint32_t car = i < count ? near[i].car : 0;
        g_watch[i].store(car, std::memory_order_relaxed);
        if (!car || n < 0 || n >= int(sizeof(text)) - 160) continue;
        float s[3], r0[3], r1[3];
        Position(base, car + 128, s);
        Position(base, car + 256, r0);
        Position(base, car + 320, r1);
        n += std::snprintf(text + n, sizeof(text) - n, " | %08X %u %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f", car,
                           unsigned(base[car + 500]), s[0], s[1], s[2], r0[0], r0[1], r0[2], r1[0], r1[1], r1[2]);
    }
    g_seq.store(seq, std::memory_order_release);
    LARECOMP_APP_INFO("[tt] U {}", static_cast<const char*>(text));
    for (int i = 0; i < kCars; ++i) {
        const uint32_t car = i < count ? near[i].car : 0;
        const uint32_t item = car && g_item_car[ItemSlot(car)].load(std::memory_order_relaxed) == car
                                  ? g_item[ItemSlot(car)].load(std::memory_order_relaxed) : 0;
        g_watch_seq[i].store(seq, std::memory_order_relaxed);
        if (!car || !Plausible(item)) {
            g_watch_model[i].store(0, std::memory_order_relaxed);
            continue;
        }
        const uint32_t container = ReadGuestU32(base, item + 24);
        const uint32_t model = Plausible(container) ? ReadGuestU32(base, container + 4) : 0;
        g_watch_model[i].store(model, std::memory_order_relaxed);
        float sim[12], r0m[12], r1m[12], snap[12];
        Matrix12(base, car + 128, sim);
        Matrix12(base, car + 256, r0m);
        Matrix12(base, car + 320, r1m);
        Matrix12(base, item + 160, snap);
        char line[1200];
        int m = std::snprintf(line, sizeof(line), "%u %08X %.3f %u %08X %08X %08X %08X %08X", seq, car,
                              ReadGuestF32(base, car + 492), unsigned(base[car + 500]), item, container, model,
                              Plausible(container) ? ReadGuestU32(base, container + 8) : 0,
                              Plausible(container) ? ReadGuestU32(base, container + 12) : 0);
        for (int j = 0; j < 12; ++j) m += std::snprintf(line + m, sizeof(line) - m, " %.5f", sim[j]);
        for (int j = 0; j < 12; ++j) m += std::snprintf(line + m, sizeof(line) - m, " %.5f", r0m[j]);
        for (int j = 0; j < 12; ++j) m += std::snprintf(line + m, sizeof(line) - m, " %.5f", r1m[j]);
        for (int j = 0; j < 12; ++j) m += std::snprintf(line + m, sizeof(line) - m, " %.5f", snap[j]);
        LARECOMP_APP_INFO("[tt] X {}", static_cast<const char*>(line));
        const uint32_t index = ReadGuestU32(base, kRenderIndex);
        const uint32_t block = Plausible(container) ? ReadGuestU32(base, container + 8 + 4 * (index & 1)) : 0;
        if (Plausible(block)) {
            float root[4], bones[6][12], motion[6];
            Floats(base, block + 16, 4, root);
            for (int b = 0; b < 6; ++b) Floats(base, block + 32 + 48 * b, 12, bones[b]);
            Floats(base, car + 208, 6, motion);
            char kline[1400];
            int n = std::snprintf(kline, sizeof(kline), "%u %08X %u", seq, car, index);
            for (int j = 0; j < 4; ++j) n += std::snprintf(kline + n, sizeof(kline) - n, " %.5f", root[j]);
            for (int b = 0; b < 6; ++b)
                for (int j = 0; j < 12; ++j) n += std::snprintf(kline + n, sizeof(kline) - n, " %.5f", bones[b][j]);
            for (int j = 0; j < 6; ++j) n += std::snprintf(kline + n, sizeof(kline) - n, " %.5f", motion[j]);
            LARECOMP_APP_INFO("[tt] K {}", static_cast<const char*>(kline));
        }
    }
    WatchedRoots(base, 'H');
}

void NoteItem(uint32_t item) {
    if (!Tracing() || !Plausible(item)) return;
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t car = ReadGuestU32(base, item + 16);
    const uint32_t seq = g_seq.load(std::memory_order_acquire);
    if (Plausible(car)) {
        g_item[ItemSlot(car)].store(item, std::memory_order_relaxed);
        g_item_car[ItemSlot(car)].store(car, std::memory_order_relaxed);
    }
    for (int i = 0; i < kCars; ++i) {
        if (g_watch[i].load(std::memory_order_relaxed) != car || !car) continue;
        if (g_drawn[i].exchange(seq, std::memory_order_relaxed) == seq) return;
        if (i < 4) Roots(base, 'E', car, item);
        static std::atomic<uint32_t> types{0};
        const uint32_t type = ReadGuestU32(base, item);
        if (Plausible(type) && types.exchange(type, std::memory_order_relaxed) != type) {
            LARECOMP_APP_INFO("[tt] V type {:08X} {:08X} {:08X} {:08X} {:08X}", type, ReadGuestU32(base, type + 28),
                              ReadGuestU32(base, type + 32), ReadGuestU32(base, type + 36),
                              ReadGuestU32(base, type + 44));
        }
        const uint32_t index = ReadGuestU32(base, kRenderIndex);
        float r[3];
        Position(base, car + ((index + 4) << 6), r);
        char text[160];
        std::snprintf(text, sizeof(text), "%u %08X %u %.4f %.4f %.4f", seq, car, index, r[0], r[1], r[2]);
        LARECOMP_APP_INFO("[tt] D {}", static_cast<const char*>(text));
        // The model is drawn from the root in the item's own block: log its height beside the car's two matrices.
        const uint32_t blocks = ReadGuestU32(base, item + 24);
        const uint32_t block = Plausible(blocks) ? ReadGuestU32(base, blocks + 4u * (index + 2u)) : 0;
        if (!Plausible(block)) return;
        float root[3], sim[3];
        for (uint32_t i = 0; i < 3; ++i) root[i] = ReadGuestF32(base, block + 16 + 4 * i);
        Position(base, car + 128, sim);
        std::snprintf(text, sizeof(text), "%u %08X %.4f %.4f %.4f", seq, car, root[1], r[1], sim[1]);
        LARECOMP_APP_INFO("[tt] B {}", static_cast<const char*>(text));
        return;
    }
}

void NoteBodyTransform(uint32_t object) {
    if (!Tracing() || !Plausible(object)) return;
    int which = -1;
    for (int i = 0; i < kCars; ++i) {
        if (g_watch_model[i].load(std::memory_order_relaxed) == object) {
            which = i;
            break;
        }
    }
    if (which < 0) return;
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t matrix = ReadGuestU32(base, object + 8);
    if (!Plausible(matrix)) return;
    const uint32_t car = g_watch[which].load(std::memory_order_relaxed);
    float m[12];
    Matrix12(base, matrix, m);
    char line[400];
    int n = std::snprintf(line, sizeof(line), "%u %08X %08X", g_watch_seq[which].load(std::memory_order_relaxed),
                          car, matrix);
    for (int j = 0; j < 12; ++j) n += std::snprintf(line + n, sizeof(line) - n, " %.5f", m[j]);
    LARECOMP_APP_INFO("[tt] T {}", static_cast<const char*>(line));
}

}  // namespace mc::traffic_trace

// The ambient (traffic) manager's update. f1 and the clock give its step; the trace counts the calls per frame.
extern "C" REX_FUNC(rex_sub_826D75D8) {
    if (Tracing()) {
        g_calls.fetch_add(1, std::memory_order_relaxed);
        const float step = ReadGuestF32(base, kGameClock + 8);
        g_call_step_us.store(step > 0.0f && step < 1.0f ? uint32_t(step * 1.0e6f) : 0u, std::memory_order_relaxed);
    }
    if (Tracing()) WatchedRoots(base, 'A');
    __imp__rex_sub_826D75D8(ctx, base);
    if (Tracing()) WatchedRoots(base, 'Z');
}

extern "C" REX_FUNC(rex_sub_821B4DE0) {
    mc::traffic_trace::NoteBodyTransform(uint32_t(ctx.r3.u64));
    __imp__rex_sub_821B4DE0(ctx, base);
}

#else  // REXGLUE_HAS_XEO3_TARGET

namespace mc::traffic_trace {
void OnHandOver(const uint8_t*, uint32_t) {}
void NoteItem(uint32_t) {}
void NoteWorld(const uint8_t*, uint32_t) {}
void NoteBodyTransform(uint32_t) {}
void Jitter() {}
}  // namespace mc::traffic_trace

#endif

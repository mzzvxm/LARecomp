// Host test of ui_glide_core.h: a movie moving a value one unit a step, drawn at several frame rates.
//   cmake --build <build dir> --target larecomp_ui_glide_test, then run it (exit 0 = passed).
#include "mc_engine/hooks/ui_glide_core.h"

#include <cmath>
#include <cstdio>
#include <initializer_list>

namespace {
using namespace larecomp::uiglide;

int failed = 0;
void check(bool ok, const char* what, int fps, double got) {
    if (!ok) {
        std::printf("FAIL: %s at %d fps (%g)\n", what, fps, got);
        ++failed;
    }
}

constexpr int64_t kPeriod = 1'000'000 / 30;  // microseconds
constexpr int64_t kDrawDelay = 3'000;        // a frame is drawn this long after its update
constexpr double kNewPosition = 0.05;        // of a step: less than this is the same picture again

struct Run {
    int distinct = 0, frames = 0;
    double least = 1e9, most = 0.0;  // movement from one frame to the next, in steps
};

// Ten seconds of a value that goes up by one a step, as ui.cpp steps a movie and ui_smooth.cpp blends it. `jitter` moves every other
// frame by that many microseconds.
Run Play(int fps, int64_t jitter) {
    Glide<float, 1> glide;
    int64_t next_due = 0, step_at = 0;
    float value = 0.0f, last = 0.0f;
    bool blending = false, seen = false;
    Run run;
    const int64_t frame = 1'000'000 / fps;
    for (int i = 0; i < fps * 10; ++i) {
        const int64_t now = 1'000'000 + i * int64_t(1'000'000) / fps + (i & 1 ? jitter : 0);
        if (Due(next_due, now, kPeriod, step_at)) {
            value += 1.0f;
            if (!seen)
                glide.Reset(&value, uint64_t(step_at)), seen = true;
            else
                glide.Step(&value, uint64_t(step_at), kPeriod);
        }
        float shown = value;
        blending = Worth(blending, uint32_t(frame), uint32_t(kPeriod));
        if (blending) glide.Eval(uint64_t(now + kDrawDelay), kPeriod, &shown);
        if (i >= fps) {  // after the first second
            const double moved = double(shown) - last;
            ++run.frames;
            if (moved > kNewPosition) ++run.distinct;
            if (moved < run.least) run.least = moved;
            if (moved > run.most) run.most = moved;
        }
        last = shown;
    }
    return run;
}
// The blend as it was before: each glide restarts from what the last frame showed, and nothing is blended below 47 FPS.
Run PlayOld(int fps) {
    int64_t next_due = 0, step_at = 0;
    float value = 0.0f, from = 0.0f, shown = 0.0f, last = 0.0f;
    uint64_t t0 = 0;
    Run run;
    for (int i = 0; i < fps * 10; ++i) {
        const int64_t now = 1'000'000 + i * int64_t(1'000'000) / fps;
        if (Due(next_due, now, kPeriod, step_at)) value += 1.0f, from = shown, t0 = uint64_t(step_at);
        shown = 1'000'000 / fps * 100 <= kPeriod * 63 ? Lerp(from, value, Alpha(uint64_t(now + kDrawDelay), t0, kPeriod)) : value;
        if (i >= fps) {
            ++run.frames;
            const double moved = double(shown) - last;
            if (moved > kNewPosition) ++run.distinct;
            if (moved < run.least) run.least = moved;
            if (moved > run.most) run.most = moved;
        }
        last = shown;
    }
    return run;
}
}  // namespace

int main() {
    for (const int fps : {30, 40, 45, 50, 60, 75, 90, 144, 240}) {
        const Run r = PlayOld(fps);
        std::printf("before, %3d fps: %6.1f positions a second, movement per frame %.3f to %.3f steps\n", fps, r.distinct / 9.0, r.least,
                    r.most);
    }
    for (const int fps : {30, 40, 45, 50, 60, 75, 90, 144, 240}) {
        for (const int64_t jitter : {int64_t(0), int64_t(400)}) {
            const Run r = Play(fps, jitter);
            std::printf("%3d fps, jitter %3d us: %6.1f positions a second, movement per frame %.3f to %.3f steps\n", fps, int(jitter),
                        r.distinct / 9.0, r.least, r.most);
            const double even = 30.0 / fps;  // one step a second thirtieth, spread over the frames
            check(r.distinct == r.frames, "a new position every frame", fps, r.distinct / 9.0);
            check(r.least >= -1e-3, "never back", fps, r.least);
            const double slack = jitter ? 0.05 : 0.005;
            check(std::fabs(r.least - even) < slack && std::fabs(r.most - even) < slack, "the same movement every frame", fps, r.most);
        }
    }
    {
        // A step that comes early (a quarter period) does not cut the glide before it short.
        Glide<float, 1> g;
        const float a = 0.0f, b = 1.0f, c = 2.0f;
        g.Reset(&a, 0);
        g.Step(&b, kPeriod, kPeriod);
        g.Step(&c, 2 * kPeriod, kPeriod);  // noted at 1.75 periods
        float shown = 0.0f;
        g.Eval(kPeriod * 7 / 4, kPeriod, &shown);
        check(std::fabs(shown - 0.75f) < 1e-3f, "the old glide runs until the new step's time", 0, shown);
        g.Eval(kPeriod * 5 / 2, kPeriod, &shown);
        check(std::fabs(shown - 1.5f) < 1e-3f, "then the new one", 0, shown);
        // A step out of turn (a menu key, ui_advance_on_input) goes on from where the picture is.
        Glide<float, 1> k;
        k.Reset(&a, 0);
        k.Step(&b, kPeriod, kPeriod);
        k.Step(&c, kPeriod * 3 / 2, kPeriod);
        k.Eval(kPeriod * 3 / 2, kPeriod, &shown);
        check(std::fabs(shown - 0.5f) < 1e-3f, "a step out of turn does not jump", 0, shown);
        k.Reset(&c, 3 * kPeriod);
        k.Eval(3 * kPeriod - 1, kPeriod, &shown);
        check(shown == c, "a cut is shown at once", 0, shown);
    }
    {
        // A step's place on the schedule stands when it is taken early.
        int64_t next_due = 0, at = 0;
        check(Due(next_due, 1000, kPeriod, at) && at == 1000, "the first step", 0, double(at));
        check(!Due(next_due, 1000 + kPeriod / 2, kPeriod, at), "not due half way", 0, double(at));
        check(Due(next_due, 1000 + kPeriod - 5000, kPeriod, at) && at == 1000 + kPeriod, "early, at its place", 0, double(at));
        check(Due(next_due, 1000 + 5 * kPeriod, kPeriod, at) && at == 1000 + 5 * kPeriod, "far behind, from now", 0, double(at));
    }
    if (!failed) std::printf("ui_glide_core_test: passed\n");
    return failed ? 1 : 0;
}

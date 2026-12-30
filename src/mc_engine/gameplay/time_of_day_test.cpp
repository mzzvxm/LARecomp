// Standalone checks of hour sources, guest hooks and real-weather polling.

#include "real_weather_wake.h"
#include "time_of_day_rules.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

int checks = 0;
int failures = 0;

void Check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAILED: %s\n", what);
    }
}

std::string Read(const std::filesystem::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void CheckSources() {
    using larecomp::tod::ResolvePin;
    int clock_reads = 0;
    int hold_reads = 0;
    float clock_hour = 11.0f;
    float held_hour = 6.0f;
    const auto clock = [&] { ++clock_reads; return clock_hour; };
    const auto held = [&] { ++hold_reads; return held_hour; };

    Check(ResolvePin(9000, 7000, true, clock, held) == 9.0f, "scene overrides a menu shot");
    Check(ResolvePin(-1, 6500, true, clock, held) == 6.5f, "menu shot overrides the clock");
    Check(clock_reads == 0 && hold_reads == 0, "scene and shot leave lower-priority sources unread");
    Check(ResolvePin(-1, -1, true, clock, held) == 11.0f, "real clock overrides hold");
    Check(clock_reads == 1 && hold_reads == 0, "clock leaves the held hour unread");

    clock_hour = -1.0f;
    Check(ResolvePin(-1, -1, false, clock, held) == -1.0f, "free-running stock clock");
    Check(hold_reads == 0, "hold is read only while armed");
    Check(ResolvePin(-1, -1, true, clock, held) == 6.0f, "first held frame uses 6H");
    held_hour = 9.0f;
    Check(ResolvePin(-1, -1, true, clock, held) == 9.0f, "next held frame uses 9H");
    Check(hold_reads == 2, "one read of the held hour per frame");
    Check(ResolvePin(0, 7000, false, clock, held) == 0.0f, "midnight is a scene request");
    Check(ResolvePin(-1, 24000, false, clock, held) == 0.0f, "shot wraps at midnight");
    held_hour = -0.5f;
    Check(ResolvePin(-1, -1, true, clock, held) == 0.0f, "held hour keeps its lower clamp");
}

void CheckPickedHour() {
    using larecomp::tod::PickedHour;
    Check(!PickedHour(12.0, -1.0f), "the hour of the settings file is no choice: the world has not been followed yet");
    Check(!PickedHour(15.2500, 15.2503f), "the hour written while following the world is no choice");
    Check(PickedHour(16.75, 15.25f) == 16.75f, "another hour is the player's");
    Check(PickedHour(0.0, 23.9f) == 0.0f, "midnight can be picked");
    Check(PickedHour(24.0, 23.0f) == 0.0f, "24H is midnight");
    Check(!PickedHour(-1.0, 12.0f) && !PickedHour(25.0, 12.0f) && !PickedHour(std::nan(""), 12.0f),
          "an hour that does not exist is ignored");
}

void CheckSkyRules() {
    using larecomp::tod::IsOneHotSky;
    using larecomp::tod::ResolveSky;
    Check(ResolveSky(-1, -1, 2, 1, false, false) == 2 &&
          ResolveSky(3, 1, 2, 0, false, false) == 3 &&
          ResolveSky(-1, 3, 2, 0, false, false) == 3 &&
          ResolveSky(-1, -1, -1, 1, true, false) == 1 &&
          ResolveSky(-1, -1, -1, -1, true, false) == -1,
          "the sky comes from the setting, scene, shot or fetched real weather, in that order");
    Check(ResolveSky(-1, -1, -1, 2, false, false) == -1 &&
          ResolveSky(2, 1, 0, 1, true, true) == -1 &&
          ResolveSky(9, 1, 0, 1, false, false) == 1 &&
          ResolveSky(-1, -1, 9, -1, false, false) == -1,
          "the game's weather, a garage and invalid indexes leave the game's sky");
    const float nice[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    const float cloudy[4] = {0.0f, 1.0f, 0.0f, 0.0f};
    const float blended[4] = {0.5f, 0.5f, 0.0f, 0.0f};
    Check(IsOneHotSky(nice, 0) && IsOneHotSky(cloudy, 1) &&
          !IsOneHotSky(blended, 0) && !IsOneHotSky(blended, 1) &&
          !IsOneHotSky(nice, 2) && !IsOneHotSky(nice, -1),
          "only one-hot weights for the held index match");
}

void CheckHooks(const std::filesystem::path& root) {
    // Both hooks run in sub_822C1FA8. The first must run before the fog call
    // and the second before the stock clock publishes the same sample.
    const std::string config = Read(root / "larecomp_config.toml");
    Check(config.contains("[[midasm_hook]]\naddress = 0x822C2858\nname = \"Hook_TimeOfDayBeforeFog\"\n\n"),
          "pin hook runs before the fog call, after the scene tick and menu camera");
    Check(config.contains("[[midasm_hook]]\naddress = 0x822F1DB0\nname = \"Hook_TimeOfDay\"\n"),
          "stock render-slot publication still happens");
    Check(config.contains("address = 0x822E8BA8\nname = \"Hook_WeatherUpdate\"\n\n") &&
          config.contains("address = 0x822E8A78\nname = \"Hook_WeatherSnap\"\n\n") &&
          config.contains("address = 0x82260FA4\nname = \"Hook_TimeOfDayAfterRestore\"\n\n") &&
          config.contains("address = 0x822F1518\nname = \"Hook_TimeOfDayWarp\"\nregisters = [\"r3\", \"f1\"]\nreturn_on_true = true\n"),
          "weather update/snap, restore and warp are hooked while hour and sky are held");

    const std::string source = Read(root / "src/mc_engine/gameplay/time_of_day.cpp");
    const auto early = source.find("void Hook_TimeOfDayBeforeFog() {");
    const auto late = source.find("void Hook_TimeOfDay(PPCRegister& r3) {");
    Check(early < late && late != std::string::npos, "both hooks are implemented");
    if (early >= late || late == std::string::npos) return;

    const std::string_view prepare(source.data() + early, late - early);
    const std::string_view publish(source.data() + late, source.size() - late);
    Check(prepare.contains("const float hour = HeldHour(&from_scene);") &&
          prepare.contains("if (hour < 0.0f)") && prepare.contains("} else {") &&
          prepare.contains("HoldHour(base, mgr, hour, previous);") &&
          prepare.contains("EnforceSkyBeforeFog(base, mgr);"),
          "fog reads the held hour and sky while the stock clock keeps running when unpinned");
    Check(publish.contains("std::exchange(g_frame_pin, FramePin{})") &&
          publish.contains("frame.manager == mgr") &&
          publish.contains("want_pin = same_manager && frame.hour >= 0.0f"),
          "publication consumes this frame's sample for the same manager");
    // The late hook decides the hour itself ONLY when the pre-fog hook did not run in this update (the fallback
    // block); otherwise it publishes the hour fog used even if the request has changed since.
    const auto fallback = publish.find("if (frame.manager != mgr) {");
    const auto fallback_end = publish.find("const bool same_manager = frame.manager == mgr;");
    const auto resolve = publish.find("larecomp::tod::ResolvePin(");
    Check(fallback != std::string_view::npos && fallback_end != std::string_view::npos && fallback < fallback_end,
          "the late hook has a fallback for an update without the pre-fog hook, before it reads the sample");
    Check(resolve == std::string_view::npos || (resolve > fallback && resolve < fallback_end &&
          publish.find("larecomp::tod::ResolvePin(", resolve + 1) == std::string_view::npos),
          "the late hook resolves the hour only inside that fallback");
    Check(publish.contains("world_clock::Publish(") &&
          publish.contains("HoldHour(base, mgr, frame.hour, ReadF32(base, mgr + kTodCurrent));") &&
          publish.find("HoldHour(base, mgr, frame.hour") <
          publish.find("mcla::gpu::world_clock::Publish("),
          "the late hook publishes the hour fog used even if the request has changed");
    Check(publish.contains("const WantedSky sky = ResolveWantedSky(base, mgr);") &&
          publish.find("const WantedSky sky = ResolveWantedSky(base, mgr);") <
          publish.find("mcla::gpu::world_clock::Publish("),
          "the renderer is given the hour and the sky after the sky was enforced");
    Check(publish.contains("if (const auto runs = g_held_day.Release(mgr)) {") &&
          publish.contains("base[mgr + kTodAuto] = *runs ? 1 : 0;") &&
          publish.contains("g_held_day.Hold(mgr, base[mgr + kTodAuto] != 0);"),
          "release restores auto-advance on the manager that was pinned");
    const auto after_restore = source.find("void Hook_TimeOfDayAfterRestore() {");
    const auto snap = source.find("void Hook_WeatherSnap() {");
    const auto update = source.find("void Hook_WeatherUpdate() {");
    const auto warp = source.find("bool Hook_TimeOfDayWarp(PPCRegister& r3, PPCRegister& f1) {");
    const auto stub = source.find("#else  // REXGLUE_HAS_XEO3_TARGET");
    Check(after_restore < snap && snap < update && update < warp && warp < stub,
          "the restore, snap, update and warp hooks are implemented");
    Check(source.find("SnapWeather(base, sky.index);", after_restore) < snap &&
          source.find("HoldHour(base, mgr, hour, restored);", after_restore) < snap,
          "a lighting snapshot restore is put back to the held hour and sky");
    Check(source.find("ForceSkyIndex(base, sky.index);", snap) < update &&
          source.find("ForceSkyIndex(base, sky.index);", update) < warp,
          "weather snap and update hooks hold the index before the game body runs");
    Check(source.find("NoteHourTakeover(", warp) < stub && source.find("return true;", warp) < stub,
          "a game hour warp is counted and skipped while the hour is held");
    Check(source.contains("if (was_forced && current != g_sky.forced_idx) NoteSkyTakeover(current, idx);") &&
          source.contains("[Weather] the game set weather {}, the setting wants {}, {} time{} in this scene") &&
          source.contains("[TimeOfDay] the game set the hour to {:.2f}, the setting wants {:.2f}, {} time{} in this scene"),
          "a live weather change is not a takeover, and a fought scene logs game, held and count once");
    Check(source.contains("void HoldHour(") && source.contains("void ClearHour()") &&
          source.contains("TickSkyTakeover();") && source.contains("ReleaseSkyTakeover();") &&
          source.contains("TickHourTakeover();") && source.contains("ReleaseHourTakeover();"),
          "scene takeover logs close on an idle gap or when a hold ends");
}

struct UnexpectedWeatherWait {};

struct WeatherWait {
    int minutes;  // zero is an untimed wait while REAL is off
    bool ready_before = false;
    std::function<void()> signal = {};
};

struct WeatherSample {
    int index;
    std::string_view location;
    bool operator==(const WeatherSample&) const = default;
};

constexpr WeatherSample kPrevious{1, "Previous City"};
constexpr WeatherSample kObsolete{2, "Obsolete City"};
constexpr WeatherSample kCurrent{3, "Current City"};

class WeatherWorkerTest {
public:
    void Enable(bool enabled, bool changed = true) {
        std::lock_guard lock(mutex_);
        Check(wake_.SetEnabled(enabled) == changed, "only a change of mode alters the wake state");
    }

    void Stop() {
        std::lock_guard lock(mutex_);
        wake_.Stop();
    }

    void Run(std::initializer_list<WeatherWait> waits, const std::function<std::optional<WeatherSample>()>& fetch) {
        FakeWait cv{waits.begin(), waits.end()};
        std::unique_lock lock(mutex_);
        try {
            wake_.Run(lock, cv, [&] {
                if (lock.owns_lock()) throw UnexpectedWeatherWait{};
                ++fetches;
                return fetch();
            }, [&](const WeatherSample& sample) {
                Check(lock.owns_lock(), "publication holds the same lock as mode changes");
                applied.push_back(sample);
            });
        } catch (const UnexpectedWeatherWait&) {
            Check(false, "weather worker follows the scripted waits and releases its lock to fetch");
        }
        Check(cv.next == cv.end, "weather worker reached every expected wait");
    }

    int fetches = 0;
    std::vector<WeatherSample> applied;

private:
    struct FakeWait {
        const WeatherWait* next;
        const WeatherWait* end;

        void wait(std::unique_lock<std::mutex>& lock, auto ready) {
            wait_for(lock, std::chrono::minutes(0), ready);
        }

        void wait_for(std::unique_lock<std::mutex>& lock, std::chrono::minutes interval, auto ready) {
            if (next == end || !lock.owns_lock()) throw UnexpectedWeatherWait{};
            const auto& step = *next++;
            Check(interval.count() == step.minutes, "worker uses the expected idle, retry or hourly wait");
            Check(ready() == step.ready_before, "worker recognizes requests queued before its wait");
            if (step.signal) {
                lock.unlock();
                step.signal();
                lock.lock();
                Check(ready(), "mode change interrupts the weather wait");
            }
        }
    };

    std::mutex mutex_;
    larecomp::weather::PollWake wake_;
};

void CheckWeatherWake() {
    for (const bool first_ok : {false, true}) {
        WeatherWorkerTest worker;
        worker.Run({
            {0, false, [&] { worker.Enable(true); }},
            {first_ok ? 60 : 5, false, [&] { worker.Enable(false); }},
            {0, false, [&] { worker.Enable(true); worker.Enable(true, false); }},
            {60},
            {60, false, [&] { worker.Stop(); }},
        }, [&]() -> std::optional<WeatherSample> {
            if (worker.fetches == 1 && !first_ok) return std::nullopt;
            return kCurrent;
        });
        Check(worker.fetches == 3, "one immediate fetch on re-enable, followed by the regular poll");
    }

    WeatherWorkerTest active;
    active.Enable(true);
    active.Run({{60, true}, {60, true}, {0, false, [&] { active.Stop(); }}}, [&] {
        active.Enable(false);
        if (active.fetches == 1) active.Enable(true);
        return kCurrent;
    });
    Check(active.fetches == 2, "a re-enable during a fetch survives until the worker is free");

    WeatherWorkerTest cancelled;
    cancelled.Enable(true);
    cancelled.Enable(false);
    cancelled.Run({{0, false, [&] { cancelled.Stop(); }}}, [] { return kObsolete; });
    Check(cancelled.fetches == 0, "disabling before the worker runs cancels the queued fetch");
}

void CheckWeatherRejections() {
    for (const bool reenable : {false, true}) {
        WeatherWorkerTest worker;
        worker.Enable(true);
        const auto fetch = [&] {
            if (worker.fetches == 1) return kPrevious;
            if (worker.fetches == 2) {
                worker.Enable(false);
                if (reenable) worker.Enable(true);
                return kObsolete;
            }
            Check(worker.applied == std::vector{kPrevious}, "the old index and city stay unpublished during the new fetch");
            return kCurrent;
        };
        if (reenable) worker.Run({{60, true}, {60}, {60, true}, {60, false, [&] { worker.Stop(); }}}, fetch);
        else worker.Run({{60, true}, {60}, {0, false, [&] { worker.Stop(); }}}, fetch);
        const auto expected = reenable ? std::vector{kPrevious, kCurrent} : std::vector{kPrevious};
        Check(worker.fetches == (reenable ? 3 : 2), "only re-enable schedules another fetch after a stale result");
        Check(worker.applied == expected, "only the current enable session publishes its index and city");
    }

    WeatherWorkerTest stopping;
    stopping.Enable(true);
    stopping.Run({{60, true}}, [&] { stopping.Stop(); return kObsolete; });
    Check(stopping.applied.empty(), "stopping rejects the in-flight result");
}

// The sky is written again on every frame the game takes it back; the log names it once per change.
void CheckForcedSkyLog() {
    larecomp::tod::ForcedSkyLog log;
    int lines = 0;
    for (int i = 0; i < 1000; ++i) lines += log.Changed(2);
    Check(lines == 1, "a sky forced on every frame is logged once");
    Check(log.Changed(0), "another sky is logged");
    Check(log.Changed(2), "going back is logged");
    log.Released();
    Check(log.Changed(2), "forcing the same sky again after a release is logged");
}

void CheckSceneTakeover() {
    using larecomp::tod::SceneTakeover;
    SceneTakeover weather;
    Check(!weather.Observe(0, 0, 10), "a matching game sky is not a takeover");
    for (int i = 0; i < 40; ++i) {
        Check(!weather.Observe(2, 0, 100 + i * 16) && !weather.Tick(100 + i * 16), "weather fights accumulate");
    }
    const auto sky = weather.Tick(100 + 39 * 16 + SceneTakeover::kIdleMs);
    Check(sky && sky->game == 2 && sky->want == 0 && sky->times == 40 && !weather.Tick(100000),
          "weather takeover logs once with game value, wanted value and count");
    SceneTakeover hour;
    for (int i = 0; i < 17; ++i) Check(!hour.Observe(12000, 0, 1000 + i * 16), "hour fights accumulate");
    const auto clock = hour.Release();
    Check(clock && clock->game == 12000 && clock->want == 0 && clock->times == 17 && !hour.Release(),
          "hour takeover logs once with game hour, held hour and count");
    SceneTakeover newer;
    Check(!newer.Observe(3, 1, 10) && !newer.Observe(3, 1, 20), "first scene counts two");
    const auto ended = newer.Observe(2, 0, 5000);
    Check(ended && ended->game == 3 && ended->want == 1 && ended->times == 2, "a new want closes the first scene");
    const auto second = newer.Release();
    Check(second && second->game == 2 && second->want == 0 && second->times == 1, "later scene has its own count");
}

// The day runs again after a held hour, whatever the game did to its flag meanwhile.
void CheckHeldDay() {
    larecomp::tod::HeldDay day;
    Check(!day.Release(1), "nothing is handed back when no hour was held");
    day.Hold(1, true);
    day.Hold(1, false);  // the hold cleared it
    Check(day.Release(1) == true, "a running day runs on after the hold");
    Check(!day.Release(1), "it is handed back once");

    day.Hold(1, false);  // the session is loading
    day.Hold(1, false);
    day.Hold(1, true);  // loaded: the game turns its day on
    day.Hold(1, false);
    Check(day.Release(1) == true, "a day the game turned on during the hold runs after it");

    day.Hold(1, false);
    day.Hold(1, false);
    Check(day.Release(1) == false, "a day the game stopped before the hold stays stopped");

    // A script stops the day and puts back what it found, as the wrapped call does it.
    const auto swap = [&day](bool runs) { const bool old = day.Runs(); day.Script(runs); return old; };
    day.Hold(1, true);
    const bool found = swap(false);
    Check(found, "a script sees the game's own value under a hold, not the cleared flag");
    day.Hold(1, false);
    Check(day.Release(1) == false, "the day stays stopped when the hold ends inside a script that stopped it");
    day.Hold(1, true);
    swap(swap(false));
    day.Hold(1, false);
    Check(day.Release(1) == true, "a script that ran wholly under the hold leaves the day running");
    day.Hold(1, false);  // the hold began while a script had the day stopped
    swap(true);
    day.Hold(1, false);
    Check(day.Release(1) == true, "the script's own restore counts under the hold");
    Check(!day.Holds(1), "nothing is held after the release");

    day.Hold(1, true);
    day.Hold(2, false);
    Check(!day.Release(1), "another manager's flag is not handed back");
}

}  // namespace

int main() {
    const auto root = std::filesystem::path(__FILE__).parent_path() / "../../..";
    CheckForcedSkyLog();
    CheckSources();
    CheckPickedHour();
    CheckSkyRules();
    CheckHeldDay();
    CheckSceneTakeover();
    CheckHooks(root);
    CheckWeatherWake();
    CheckWeatherRejections();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}

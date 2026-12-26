// Compare the pause menu overlays with the decisions made before migration.
// The test loads the authored TOML and uses the same rule interpreter as the game.
#include "ui_expr_auto.h"
#include "ui_expr_rules.h"

#include "gpu/city_refl_setting.h"
#include "gpu/city_rt_rules.h"
#include "gpu/denoiser_setting.h"
#include "gpu/gi_setting.h"
#include "gpu/latency.h"
#include "gpu/latency_xell_pacing.h"
#include "gpu/ray_regen_rules.h"
#include "gpu/rtao_setting.h"
#include "gpu/upscale_modes.h"
#include "gpu/volumetrics_level.h"
#include "gpu/volumetrics_strength.h"
#include "mc_engine/menus/pause_parity_rows.h"
#include "mc_engine/menus/xess_menu_facts.h"
#include "mc_engine/menus/metalfx_menu_facts.h"
#include "os/platform_name.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace {
// The menu and machine facts publish the same platform to the rules.
#if defined(__APPLE__)
static_assert(std::string_view(larecomp::os::PlatformName()) == "macos");
#elif defined(_WIN32)
static_assert(std::string_view(larecomp::os::PlatformName()) == "windows");
#else
static_assert(std::string_view(larecomp::os::PlatformName()) == "linux");
#endif
using namespace larecomp::uiexpr;
namespace gc = mcla::gpu::gpu_class;
namespace city = mcla::gpu::city_refl_setting;
namespace gi = mcla::gpu::gi_setting;
namespace rtao = mcla::gpu::rtao_setting;
namespace vol = mcla::gpu::volumetrics;
constexpr bool flags[] = {false, true};
constexpr std::string_view levels[] = {"auto", "off", "high", "ultra"};
constexpr std::string_view ao_levels[] = {"auto", "off", "on", "high", "ultra", "rt"};
constexpr gc::GpuClass classes[] = {gc::GpuClass::kLow, gc::GpuClass::kMid, gc::GpuClass::kHigh};
constexpr gc::RtTier tiers[] = {gc::RtTier::kNone, gc::RtTier::kWeak, gc::RtTier::kStrong};
int checks = 0;
int failures = 0;

void Check(bool equal, std::string_view row, std::string_view field) {
    ++checks;
    if (!equal) {
        if (failures < 25) std::printf("FAIL %.*s %.*s\n", int(row.size()), row.data(), int(field.size()), field.data());
        ++failures;
    }
}

struct Fixture final : Env {
    const RuleBook& rules;
    const AutoCatalog autos = MenuAutoDescriptors();
    std::map<std::string, Value, std::less<>> settings, facts;
    bool native = true;
    std::optional<mcla::gpu::XessFgAvailability> native_fg;
    std::optional<mcla::gpu::latency::XellAvailability> native_xell;
#if defined(__APPLE__)
    std::optional<mcla::gpu::UpscalerAvailability> native_upscaler;
    std::optional<mcla::gpu::FrameGenerationAvailability> native_metalfx_fg;
#endif

    explicit Fixture(const RuleBook& rules) : rules(rules) { B("live.xell_display_same", true); }
    Value Setting(std::string_view key) const override { return Get(settings, key); }
    Value Fact(std::string_view key) const override {
#if defined(__APPLE__)
        if (native_upscaler) {
            if (auto fact = mcla_menu::MetalFxMenuFact(key, [&] { return *native_upscaler; })) return *fact;
        }
        if (native_metalfx_fg) {
            if (auto fact = mcla_menu::MetalFxFrameGenerationFact(key, ValueText(Setting("mcla_gpu_frame_generation")),
                    [&] { return *native_metalfx_fg; })) return *fact;
        }
#endif
        if (native_fg && native_xell && (key.starts_with("features.frame_generation.xess") ||
                                        key.starts_with("features.latency.xell") ||
                                        key.starts_with("live.xell_") || key == "live.xess_multiplier"))
            return mcla_menu::XessMenuFact(key, *native_fg, *native_xell);
        return Get(facts, key);
    }
    Value Renderer() const override { return Value::String(native ? "native" : "xenia"); }
    const AutoDescriptor* Auto(std::string_view key) const override {
        auto it = autos.find(key);
        return it == autos.end() ? nullptr : &it->second;
    }
    const Def* DefOf(std::string_view key) const override { return rules.Definition(key); }

    static Value Get(const std::map<std::string, Value, std::less<>>& values, std::string_view key) {
        auto it = values.find(key);
        return it == values.end() ? Value{} : it->second;
    }
    void S(std::string_view key, std::string_view value) {
        settings[std::string(key)] = Value::String(std::string(value));
    }
    void B(const char* key, bool value) { facts[key] = Value::Bool(value); }
    void F(const char* key, std::string_view value) { facts[key] = Value::String(std::string(value)); }
    void N(const char* key, double value) { facts[key] = Value::Number(value); }
    RuleView Row(std::string_view id) const {
        const auto* rule = rules.Row(id);
        if (!rule) throw std::runtime_error("Missing row " + std::string(id));
        return RuleView(*rule, *this, &rules);
    }
    void State(std::string_view id, bool enabled, std::string_view suffix = {},
               std::string_view label = {}, bool restart = false) const {
        const auto row = Row(id);
        const auto* state = row.State();
        Check((!state || (*state)["enabled"].value_or(true)) == enabled, id, "enabled");
        const auto suffix_template = state ? (*state)["suffix"].value_or(std::string_view{}) : std::string_view{};
        Check(ExpandTemplate(suffix_template, *this).value_or("") == suffix, id, "suffix");
        const auto variant = row.Field("label").value_or(std::string_view{});
        Check((state ? (*state)["label"].value_or(variant) : variant) == label, id, "label override");
        Check((state && (*state)["needs_restart"].value_or(false)) == restart, id, "restart");
    }
    void Decodes(std::string_view id, std::string_view expected) const {
        const auto row = Row(id);
        Check(ValueText(Decode(row.Owner("decode").decode, *this)) == expected, id, "decode");
    }
    void Label(std::string_view id, std::string_view value, std::string_view setting, std::string_view expected,
               std::optional<double> number = {}, const char* format = "%g", std::string_view fallback = "AUTO") const {
        const auto row = Row(id);
        const toml::table* entry = nullptr;
        for (const auto* choice : row.Choices())
            if ((*choice)["id"].value_or(std::string_view{}) == value) entry = choice;
        Check(row.Label(value, entry, fallback, setting, number, format).value_or("") == expected, id, "value label");
    }
};

std::vector<std::string> Ids(const RuleView& row) {
    std::vector<std::string> result;
    for (const auto* item : row.Choices()) result.push_back((*item)["id"].value_or(std::string{}));
    return result;
}

void Lighting(Fixture& f) {
    constexpr const char* class_rows[] = {
        "PM_RxGpuShadowFilter", "PM_RxGpuShadowDetail", "PM_RxGpuRoadRefl",
        nullptr, "PM_RxGpuSunShafts", "PM_RxGpuSsgi", "PM_RxGpuTrafficShadows", nullptr,
        nullptr /* the occlusion: its AUTO is the class cell or `rt` (rtao_setting.h), held below with the other labels */,
        "PM_RxGpuHeadlights", "PM_RxGpuLightShadows", "PM_RxGpuVolumetrics", nullptr,
        "PM_RxGpuSsr", "PM_RxGpuNeonLight", "PM_RxGpuCarShadowMap",
    };
    static_assert(std::size(class_rows) == gc::kEffectCount);
    Check(Ids(f.Row("PM_RxGpuCarRefl")) == (std::vector<std::string>{"off", "on"}),
          "CAR REFLECTIONS", "same On/Off choices on every GPU");
    for (const auto word : vol::kStrengthWords) {
        f.S("mcla_gpu_vol_strength", word);
        f.Decodes("PM_RxGpuVolStrength", word);
    }
    for (const auto word : {"", "unknown", "6"}) {
        f.S("mcla_gpu_vol_strength", word);
        f.Decodes("PM_RxGpuVolStrength", vol::kDefaultStrengthWord);
    }
    for (const auto cls : classes) for (const auto tier : tiers) for (bool handheld : flags) {
        f.F("gpu.class", gc::ClassName(cls));
        f.F("gpu.rt_tier", gc::RtTierName(tier));
        f.F("gpu.rt_rung", gc::RtTierName(gc::RtRung(cls, tier)));
        f.B("gpu.handheld", handheld);
        for (int i = 0; i < gc::kEffectCount; ++i) {
            const auto effect = gc::Effect(i);
            const auto cvar = gc::CvarName(effect);
            if (class_rows[i]) {
                f.S(cvar, "auto");
                f.Decodes(class_rows[i], gc::CellFor(effect, cls, handheld));
            }
        }
        f.S("mcla_gpu_rt_reflections", "auto");
        f.Decodes("PM_RxGpuRtCityRefl", "on");
        constexpr std::string_view scale_rows[] = {
            "PM_RxLodCity", "PM_RxLodTraffic", "PM_RxUnspawn", "PM_RxPedDensity", "PM_RxParkedCars",
        };
        for (int i = 0; i < gc::kScaleCount; ++i) {
            const auto scale = gc::Scale(i);
            const auto& info = gc::ScaleOf(scale);
            f.settings[std::string(info.cvar)] = Value::Number(info.zero_is_auto ? 0.0 : -1.0);
            f.Decodes(scale_rows[i], FormatNumber(gc::ScaleCell(scale, cls)));
        }
        for (bool shadows : flags) {
            f.settings["perf_no_shadows"] = Value::Bool(!shadows);
            for (const auto row : {"PM_RxFoliage", "PM_RxGpuShadowDetail", "PM_RxGpuShadowFilter", "PM_RxGpuTrafficShadows"})
                f.State(row, shadows, shadows ? "" : " (SUN OFF)");
            f.Label("PM_RxGpuShadowFilter", "pcss", "", "ULTRA", {}, "%g", "ULTRA");
        }
        for (bool api : flags) for (const auto contact : levels) {
            f.B("api.city_rt_shadows", api);
            f.S("mcla_gpu_contact_shadows", contact);
            const bool available = api && tier != gc::RtTier::kNone;
            const auto suffix = available ? "" : " (NO RT GPU)";
            f.State("PM_RxGpuRtShadows", available, suffix);
            for (const auto ao : {"off", "on", "rt"}) for (const auto car_rt : {"off", "ao", "contact", "both"}) {
                f.S("mcla_gpu_ao", ao);
                f.S("mcla_gpu_ao_rt", car_rt);
                const bool disabled_for_ao = car_rt == std::string_view("ao") && ao == std::string_view("off");
                const bool car_rt_available = tier != gc::RtTier::kNone && !disabled_for_ao;
                f.State("PM_RxGpuCarAoRt", car_rt_available,
                        tier == gc::RtTier::kNone ? " (NO RT GPU)" : "",
                        tier == gc::RtTier::kNone ? "CAR AO RT" : "");
                const auto state = f.Row("PM_RxGpuCarAoRt").State();
                const std::string_view reason = state ? (*state)["reason"].value_or(std::string_view{}) : std::string_view{};
                Check(reason == (disabled_for_ao && tier != gc::RtTier::kNone
                                     ? std::string_view("Ambient occlusion is off.")
                                     : std::string_view{}),
                      "PM_RxGpuCarAoRt", "disable reason");
            }
            f.S("mcla_gpu_rt_shadows", "auto");
            f.Decodes("PM_RxGpuRtShadows", "off");
        }
        for (bool built : flags) for (const auto ao : ao_levels) for (const auto ss : levels)
            for (const auto rt : levels) for (bool replaced : flags) {
                const auto ss_word = gc::ResolveFor(cls, handheld, gc::Effect::kSsgi, ss);
                // RTAO: the occlusion is on when its decision keeps a screen level or runs rays (the pass's own readiness is its own fact, built here as the bounce light's)
                const auto ao_decision = rtao::Decide(cls, true, tier, rtao::ParseChoice(ao), built);
                const bool ao_on = ao_decision.screen != mcla::gpu::host_plan::Level::kOff || ao_decision.rt;
                const auto decision = gi::Decide(cls, tier, rt, built);
                f.B("build.rt_gi_update_built", built);
                f.B("live.rt_gi_replaces_bounce", replaced);
                f.B("live.rtao_pass_built", built);
                f.S("mcla_gpu_ao", ao);
                f.S("mcla_gpu_ssgi", ss);
                f.S("mcla_gpu_rt_gi", rt);
                f.State("PM_RxGpuAoLevel", ao_on);
                if (ao == "auto" || ao == "high" || ao == "ultra") f.Decodes("PM_RxGpuAo", "on");
                for (const auto fixed : {rtao::Choice::kOff, rtao::Choice::kOn, rtao::Choice::kRt})
                    f.Label("PM_RxGpuAo", rtao::kValues[uint8_t(fixed)], "mcla_gpu_ao",
                            fixed == rtao::Choice::kRt && ao_decision.gate == rtao::Gate::kRuns ? "RT" : rtao::ValueLabel(fixed, ao_decision.gate),
                            {}, "%g", fixed == rtao::Choice::kRt ? "RT" : rtao::kNames[uint8_t(fixed)]);
                f.State("PM_RxGpuSsgi", ao_on, replaced ? gi::kReplacedSuffix : "");
                f.State("PM_RxGpuRtGi", gi::RowEnabled(decision.gate), gi::RowSuffix(decision.gate));
                if (rt == "auto") f.Decodes("PM_RxGpuRtGi", "off");
                f.State("PM_RxGpuSsgiLevel", gi::AnyBounceLight(ao_on && (ss_word == "high" || ss_word == "ultra"), decision));
            }
        for (auto word : {"auto", "off", "on"}) {
            f.S("mcla_gpu_headlights", word);
            f.State("PM_RxGpuLightShadows", gc::ResolveFor(cls, handheld, gc::Effect::kHeadlights, word) == "on");
        }
        for (auto word : {"auto", "off", "medium", "high", "ultra"}) {
            f.S("mcla_gpu_volumetrics", word);
            const auto quality = mcla::gpu::volumetrics::Resolve(cls, word);
            f.State("PM_RxGpuVolStrength", mcla::gpu::volumetrics::On(quality.level));
        }
        for (const auto pair : {std::pair{"PM_RxGpuCarAoRt", "mcla_gpu_ao_rt"},
                                std::pair{"PM_RxGpuRtLights", "mcla_gpu_rt_lights"},
                                std::pair{"PM_RxGpuSsrRt", "mcla_gpu_ssr_rt"}}) {
            f.S(pair.second, "auto");
            f.Decodes(pair.first, "off");
        }
        for (bool api : flags) for (auto car_word : {"auto", "on", "off"}) for (auto rt_word : {"auto", "off", "on"}) {
            f.B("api.car_rt", api);
            f.S("mcla_gpu_car_selfrefl", car_word);
            f.S("mcla_gpu_car_selfrefl_rt", rt_word);
            const auto base = gc::ResolveFor(cls, handheld, gc::Effect::kCarSelfRefl, car_word);
            const bool rt = std::string_view(rt_word) == "on";
            f.Decodes("PM_RxGpuCarSelfRefl", base);
            f.Decodes("PM_RxGpuCarSelfReflRt", rt ? "on" : "off");
            const bool car_rt = api && base == "on" && rt;
            for (const auto city_word : {"auto", "off", "on", "high", "ultra"}) for (auto data : {city::Data::kUnknown, city::Data::kReady, city::Data::kBuilding, city::Data::kUnavailable}) {
                f.F("live.city_data", data == city::Data::kBuilding ? "building" :
                    data == city::Data::kUnavailable ? "unavailable" : data == city::Data::kReady ? "ready" : "unknown");
                f.S("mcla_gpu_rt_reflections", city_word);
                const auto decision = city::DecidePaint(cls, tier, city_word, car_rt, data);
                f.State("PM_RxGpuRtCityRefl", city::RowEnabled(decision.gate), city::RowSuffix(decision.gate),
                        decision.gate == city::Gate::kRuns ? "" : city::RowLabel(decision.gate));
            }
        }
    }
}

void Display(Fixture& f) {
    {
        Fixture mac(f.rules);
        mac.F("os.name", "macos");
        mac.settings["fullscreen"] = Value::Bool(true);
        mac.settings["fullscreen_exclusive"] = Value::Bool(false);
        mac.F("display.primary.size", "4608X2592");
        mac.F("live.render_output_size", "3840X2160");
        for (const auto* size : {"3840X2160", "4608X2592", "5120X2880", "6016X3384", "7680X4320"}) {
            mac.F("live.render_output_size", size);
            mac.State("PM_RxResolution", false, std::string(" (") + size + ")");
        }
        mac.S("mcla_gpu_metalfx_mode", "auto");
        mac.B("live.frame_generation_running", false);
        mac.N("live.metalfx_auto_fps", 30);
        mac.State("PM_RxFpsCap", true, " (AUTO MAX 30)");
        mac.N("live.metalfx_auto_fps", 60);
        mac.State("PM_RxFpsCap", true, " (AUTO MAX 60)");
        mac.B("live.frame_generation_running", true);
        mac.State("PM_RxFpsCap", false, " (GEN; AUTO 60)");
        mac.N("live.metalfx_auto_fps", 30);
        mac.State("PM_RxFpsCap", false, " (GEN; AUTO 30)");
        mac.S("mcla_gpu_metalfx_mode", "quality");
        mac.B("live.frame_generation_running", false);
        mac.State("PM_RxFpsCap", true);
    }
    for (bool fullscreen : flags) for (bool exclusive : flags) for (bool supported : flags)
        for (bool fixed : flags) for (bool resize : flags) for (bool size : flags) {
            f.settings["fullscreen"] = Value::Bool(fullscreen);
            f.settings["fullscreen_exclusive"] = Value::Bool(exclusive);
            f.B("os.exclusive_fullscreen", supported);
            f.B("os.window_size_fixed", fixed);
            f.B("os.live_window_resize", resize);
            f.facts["display.primary.size"] = size ? Value::String("3840X2160") : Value{};
            f.facts["live.output_size"] = size ? Value::String("1280X800") : Value{};
            const auto mode = !fullscreen ? "windowed" : exclusive && supported ? "fullscreen" : "borderless";
            const auto row = f.Row("PM_RxDisplayMode");
            Check(ValueText(Decode(row.Owner("decode").decode, f)) == mode, "DISPLAY MODE", "decode");
            Check(row.Choices().size() == (supported ? 3u : 2u), "DISPLAY MODE", "count");
            const auto resolution = f.Row("PM_RxResolution");
            Check(resolution.Field("values_from")["generator"].value_or("") == std::string_view("display.sizes"),
                  "RESOLUTION", "generator");
            Check(resolution.Field("setting").value_or("") ==
                    std::string_view(std::string_view(mode) == "fullscreen" ? "fullscreen_resolution" : ""),
                  "RESOLUTION", "write target");
            const bool borderless = std::string_view(mode) == "borderless";
            const bool restart = !fullscreen && !fixed && !resize;
            const auto suffix = borderless ? (size ? " (3840X2160)" : " (DISPLAY)") :
                !fullscreen && fixed ? (size ? " (1280X800)" : " (FIXED)") : restart ? " (RESTART)" : "";
            f.State("PM_RxResolution", !borderless && !fixed, suffix, {}, restart);
        }
    for (bool hdr : flags) for (bool wide : flags) for (bool portuguese : flags) {
        f.B("live.hdr_active", hdr);
        f.B("live.ultrawide_active", wide);
        f.B("install.portuguese_text", portuguese);
        f.N("features.hdr.auto_paper_white_nits", 240);
        f.N("features.hdr.auto_peak_nits", 1000);
        for (auto row : {"PM_RxGpuHdrWhite", "PM_RxGpuHdrPeak", "PM_RxGpuHdrHighlights", "PM_RxGpuHdrTest"})
            f.State(row, hdr, hdr ? "" : " (HDR OFF)");
        f.settings["mcla_gpu_hdr_paper_white_nits"] = Value::Number(0);
        f.settings["mcla_gpu_hdr_peak_nits"] = Value::Number(0);
        f.Decodes("PM_RxGpuHdrWhite", "240");
        f.Decodes("PM_RxGpuHdrPeak", "1000");
        f.State("PM_RxHudWidth", wide, wide ? "" : " (16X9: NO EFFECT)");
        Check(f.Row("PM_RxLanguage").Choices().size() == (portuguese ? 7u : 6u), "LANGUAGE", "count");
    }
    for (bool forced : flags) for (const auto driver : {"larecomp", "d3d12", "vulkan"}) {
        f.B("live.renderer_forced", forced);
        f.F("live.renderer_choice", driver);
        f.State("PM_RxDbgRenderer", !forced, forced ? " (LAUNCH OPTION)" : " (RESTART)", {}, !forced);
        const auto row = f.Row("PM_RxDbgRenderer");
        Check(ValueText(Decode(row.Owner("decode").decode, f)) == driver, "RENDERER", "decode");
    }
    for (auto row : {"PM_RxTrigThrottle", "PM_RxTrigBrake"}) for (int n = 1; n <= 8; ++n)
        f.Label(row, NumberId(n), "", mcla_menu::parity::TriggerStrengthLabel(n), n, "%.0f", NumberId(n));
    f.Label("PM_RxAiDiff", "-1", "", "STOCK");
    f.Label("PM_RxRbNitroStart", "-1", "", "STOCK");
    f.Label("PM_RxGpuHdrHighlights", "1", "", "NORMAL");
    f.Label("PM_RxGpuHdrHighlights", "1.5", "", "BRIGHT");
    f.Label("PM_RxGpuHdrHighlights", "2", "", "BRIGHTER");
    f.Label("PM_RxGpuHdrHighlights", "3", "", "BRIGHTEST");
    f.Label("PM_RxHudWidth", "-1", "", "AUTO");
    f.Label("PM_RxHudWidth", "0", "", "CENTERED");
    f.Label("PM_RxHudWidth", "50", "", "HALFWAY");
    f.Label("PM_RxHudWidth", "100", "", "EDGES");
}

void Upscaling(Fixture& f) {
    for (bool native : flags) for (auto chosen : {"off", "fsr31", "fsr4", "dlss"})
        for (bool fsr1 : flags) for (bool fsr31 : flags) for (bool fsr4 : flags)
            for (auto dlss : {"no", "ready", "needs_setup", "after_restart"})
                for (auto kept : {"off", "fsr31", "fsr4"}) for (bool switching : flags) {
                    f.native = native;
                    f.S("mcla_gpu_upscaler", chosen);
                    f.settings["mcla_gpu_fsr"] = Value::Bool(fsr1);
                    f.settings["disable_msaa"] = Value::Bool(switching);
                    f.B("features.upscalers.fsr31", fsr31);
                    f.B("features.upscalers.fsr4", fsr4);
                    f.F("features.upscalers.dlss", dlss);
                    f.B("live.dlss_waits_for_restart", std::string_view(dlss) == "after_restart");
                    f.F("live.kept_upscaler", kept);
                    f.B("live.msaa_switching", switching);
                    f.F("live.upscaler_state", switching ? "switching" : "ok");
                    const auto selected = std::string_view(chosen);
                    const auto status = std::string_view(dlss);
                    const bool restart = selected == "dlss" && status == "after_restart";
                    const bool ready = (selected == "dlss" && status == "ready") ||
                        (selected == "fsr31" && fsr31) || (selected == "fsr4" && fsr4);
                    const std::string_view shown = ready || (selected == "dlss" && status != "no")
                        ? selected : fsr1 ? "fsr1" : "off";
                    const std::string_view active = ready ? selected : restart ? kept : "off";
                    const auto aa_suffix = active == "fsr31" ? " (FSR 3.1 ON)" : active == "fsr4"
                        ? " (FSR 4 ON)" : active == "dlss" ? " (DLSS ON)" : "";
                    const auto upsc = f.Row("PM_RxGpuUpsc");
                    Check(ValueText(Decode(upsc.Owner("decode").decode, f)) == shown, "UPSCALING", "decode");
                    Check(upsc.Choices().size() == size_t(2 + fsr31 + fsr4 + (status != "no")), "UPSCALING", "count");
                    f.State("PM_RxGpuUpsc", true, restart ? " (RESTART)" : switching ? " (APPLYING)" : "", {}, restart);
                    f.State("PM_RxGpuAa", active == "off", aa_suffix);
                    f.State("PM_RxMsaa", !native || active == "off", !native ? " (RESTART)" :
                            active != "off" ? aa_suffix : switching ? " (APPLYING)" : "", {}, !native);
                    const auto mode = !native || shown == "off" ? "RENDER SCALE" : shown == "dlss" ? "DLSS MODE" :
                        shown == "fsr1" ? "FSR 1 MODE" : shown == "fsr31" ? "FSR 3.1 MODE" : "FSR 4 MODE";
                    const bool dlss_grey = native && shown == "dlss" && active != "dlss";
                    // A kept upscaler can only be a previously running FSR or off.
                    f.State("PM_RxGpuUpscMode", !dlss_grey, !native || (dlss_grey && restart) ?
                            " (RESTART)" : dlss_grey && status == "needs_setup" ? " (SETUP)" : "",
                            mode, !native || (dlss_grey && restart));
                    const bool sharp = shown == "fsr1" || active == "fsr31" || active == "fsr4";
                    f.State("PM_RxGpuUpscSharp", sharp, sharp ? "" : " (FSR ONLY)");
                }
    f.native = true;
    for (auto mode : {"fsr31", "fsr4"}) {
        f.S("mcla_gpu_upscaler", mode);
        f.B("features.upscalers.fsr31", true);
        f.B("features.upscalers.fsr4", true);
        const auto row = f.Row("PM_RxGpuUpscMode");
        Check(row.Choices().size() == std::size(mcla::gpu::upscale_modes::kFsrModes),
              "FSR MODE", "shared value set");
        for (const auto& value : mcla::gpu::upscale_modes::kFsrModes) {
            const std::string_view name = value.name;
            const std::string base(name == "ULTRA PERFORMANCE" ? "ULTRA PERF." : name);
            f.Label("PM_RxGpuUpscMode", value.cvar, "", base + " (" + std::to_string(value.percent) + "%)");
        }
    }
    f.S("mcla_gpu_upscaler", "off");
    f.settings["mcla_gpu_fsr"] = Value::Bool(true);
    const auto fsr1 = f.Row("PM_RxGpuUpscMode");
    Check(fsr1.Field("values_from")["generator"].value_or("") == std::string_view("render_scale.fsr1_modes"),
          "FSR 1 MODE", "generator");
    for (bool custom : flags) {
        f.B("live.fsr1_preset_custom", custom);
        const auto choices = f.Row("PM_RxGpuUpsc").Choices();
        const auto* writes = (*choices[1])["writes"].as_array();
        Check(writes && writes->size() == (custom ? 3u : 2u), "FSR 1", "write default only for custom");
        if (writes && !writes->empty()) {
            Check((*writes->get(0)->as_table())["setting"].value_or("") == std::string_view("mcla_gpu_upscaler"),
                  "FSR 1", "disable the old upscaler first");
            Check((*writes->get(writes->size() - 1)->as_table())["setting"].value_or("") == std::string_view("mcla_gpu_fsr"),
                  "FSR 1", "enable the new upscaler last");
        }
    }
    f.S("mcla_gpu_upscaler", "dlss");
    f.F("features.upscalers.dlss", "ready");
    f.B("live.dlss_waits_for_restart", false);
    for (bool refused : flags) {
        std::vector<Value> ids;
        if (refused) for (const auto& mode : mcla::gpu::upscale_modes::kDlssModes) ids.push_back(Value::String(mode.cvar));
        f.facts["features.upscalers.dlss_modes_refused"] = Value::List(std::move(ids));
        for (const auto& mode : mcla::gpu::upscale_modes::kDlssModes) {
            const std::string_view name = mode.name;
            const std::string base(name == "ULTRA PERFORMANCE" ? "ULTRA PERF." : name);
            f.Label("PM_RxGpuUpscMode", mode.cvar, "", base + (refused ? " (N/A)" :
                    " (" + std::to_string(mode.percent) + "%)"));
        }
    }
}

void MetalFxRows(const RuleBook& rules) {
    Fixture f(rules);
    f.S("mcla_gpu_upscaler", "metalfx");
    f.S("mcla_gpu_metalfx_mode", "native_aa");
    f.settings["mcla_gpu_fsr"] = Value::Bool(false);
    f.F("os.name", "macos");
#if defined(__APPLE__)
    f.native_upscaler.emplace();
    f.native_metalfx_fg.emplace();
    f.native_metalfx_fg->probed = f.native_metalfx_fg->available = true;
    f.S("mcla_gpu_frame_generation", "off");
    Check(f.Row("PM_RxGpuFrameGen").IsListed(), "METALFX FG", "available row listed while off");
    auto fg_ids = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(fg_ids.begin(), fg_ids.end(), "off") != fg_ids.end(), "METALFX FG", "off choice");
    f.State("PM_RxGpuFrameGenFps", false);
    const auto* fps_off = f.Row("PM_RxGpuFrameGenFps").State();
    Check(fps_off && (*fps_off)["reason"].value_or("") == std::string_view("Frame generation is off or unavailable."),
          "METALFX FG", "off cap has the shared reason");
    f.S("mcla_gpu_frame_generation", "metalfx");
    fg_ids = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(fg_ids.begin(), fg_ids.end(), "metalfx") != fg_ids.end(), "METALFX FG", "available choice");
    f.Label("PM_RxGpuFrameGen", "metalfx", "", "MetalFX");
    Check(std::find(fg_ids.begin(), fg_ids.end(), "fsr31") == fg_ids.end(), "METALFX FG", "no FSR choice on Mac");
    f.State("PM_RxGpuFrameGen", true, " (APPLYING)", "FRAME GEN");
    f.B("live.frame_generation_resting", true);
    f.State("PM_RxGpuFrameGen", true, " (NOT IN MENUS)", "FRAME GEN");
    f.B("live.frame_generation_resting", false);
    f.State("PM_RxGpuFrameGenFps", true);
    f.native_metalfx_fg->running = true;
    f.State("PM_RxGpuFrameGen", true);
    f.native_metalfx_fg->running = false;
    f.native_metalfx_fg->no_room = true;
    f.Label("PM_RxGpuFrameGen", "metalfx", "", "MetalFX (NO ROOM)");
    f.native_metalfx_fg->no_room = false;
    f.native_metalfx_fg->recovering = true;
    f.Label("PM_RxGpuFrameGen", "metalfx", "", "MetalFX (PAUSED)");
    f.native_metalfx_fg->recovering = false;
    f.native_metalfx_fg->failed = true;
    f.native_metalfx_fg->available = false;
    f.Label("PM_RxGpuFrameGen", "metalfx", "", "MetalFX (FAILED)");
    f.S("mcla_gpu_frame_generation", "off");
    fg_ids = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(fg_ids.begin(), fg_ids.end(), "metalfx") != fg_ids.end(), "METALFX FG", "failed choice remains listed for retry");
    f.S("mcla_gpu_frame_generation", "metalfx");
    f.native_metalfx_fg->failed = false;
    f.native_metalfx_fg->available = false;
    f.native_metalfx_fg->running = false;
    f.S("mcla_gpu_frame_generation", "off");
    fg_ids = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(fg_ids.begin(), fg_ids.end(), "metalfx") == fg_ids.end(), "METALFX FG", "unsupported choice hidden");
    f.native_upscaler->metalfx_probed = f.native_upscaler->metalfx = true;
    f.native_upscaler->metalfx_modes = 31;
    f.native_upscaler->running = mcla::gpu::Upscaler::kMetalFx;
    f.F("live.active_upscaler", "off");
#else
    f.B("live.metalfx_available", true);
    f.F("live.active_upscaler", "metalfx");
#endif
    f.Decodes("PM_RxGpuUpsc", "metalfx");
    f.Label("PM_RxGpuUpsc", "metalfx", "", "MetalFX");
    auto ids = Ids(f.Row("PM_RxGpuUpsc"));
    Check(std::find(ids.begin(), ids.end(), "metalfx") != ids.end(), "METALFX", "available on macOS");
    Check(f.Row("PM_RxGpuUpscMode").Field("setting").value_or(std::string_view{}) == "mcla_gpu_metalfx_mode",
          "METALFX", "separate quality setting");
    f.S("mcla_gpu_metalfx_mode", "auto");
    f.Label("PM_RxGpuUpscMode", "auto", "", "AUTO");
#if defined(__APPLE__)
    f.State("PM_RxGpuUpscMode", true, "", "MetalFX MODE");
    f.native_upscaler->metalfx_auto_chosen = true;
    f.native_upscaler->metalfx_auto_mode = mcla::gpu::UpscaleMode::kPerformance;
    f.native_upscaler->metalfx_auto_fps = 30;
    Check(ValueText(f.Fact("live.metalfx_auto_mode")) == "performance", "METALFX", "auto mode live fact");
    Check(ValueText(f.Fact("live.metalfx_auto_fps")) == "30", "METALFX", "auto fps live fact");
#else
    f.F("live.metalfx_auto_mode", "performance");
#endif
    f.State("PM_RxGpuUpscMode", true, "", "AUTO USES PERFORMANCE");
    const std::array<std::pair<const char*, const char*>, 5> auto_labels{{
        {"native_aa", "AUTO USES NATIVE AA"}, {"quality", "AUTO USES QUALITY"},
        {"balanced", "AUTO USES BALANCED"}, {"performance", "AUTO USES PERFORMANCE"},
        {"ultra_performance", "AUTO USES ULTRA PERF."},
    }};
    for (size_t i = 0; i < auto_labels.size(); ++i) {
#if defined(__APPLE__)
        f.native_upscaler->metalfx_auto_mode = mcla::gpu::UpscaleMode(i);
#else
        f.F("live.metalfx_auto_mode", auto_labels[i].first);
#endif
        f.State("PM_RxGpuUpscMode", true, "", auto_labels[i].second);
    }
    f.S("mcla_gpu_metalfx_mode", "quality");
    f.State("PM_RxGpuUpscMode", true, "", "MetalFX MODE");
    f.Label("PM_RxGpuUpscMode", "quality", "", "QUALITY (67%)");
    f.State("PM_RxGpuAa", false, " (MetalFX ON)");
    f.State("PM_RxMsaa", false, " (MetalFX ON)");
#if defined(__APPLE__)
    f.native_upscaler->running = mcla::gpu::Upscaler::kOff;
    f.State("PM_RxGpuAa", true);
    f.State("PM_RxMsaa", true);
    f.S("mcla_gpu_upscaler", "off");
    ids = Ids(f.Row("PM_RxGpuUpsc"));
    Check(std::find(ids.begin(), ids.end(), "metalfx") != ids.end(), "METALFX", "can reselect after turning off");
    f.S("mcla_gpu_upscaler", "metalfx");
    f.native_upscaler->running = mcla::gpu::Upscaler::kMetalFx;
    f.native_upscaler->metalfx_modes = (1u << 0) | (1u << 1);
    Check(Ids(f.Row("PM_RxGpuUpscMode")) == (std::vector<std::string>{"auto", "native_aa", "quality"}),
          "METALFX", "only supported modes offered");
#endif
    f.F("os.name", "linux");
    ids = Ids(f.Row("PM_RxGpuUpsc"));
    Check(std::find(ids.begin(), ids.end(), "metalfx") == ids.end(), "METALFX", "hidden on Linux");
    f.F("os.name", "macos");
#if defined(__APPLE__)
    f.native_upscaler->metalfx = false;
#else
    f.B("live.metalfx_available", false);
#endif
    ids = Ids(f.Row("PM_RxGpuUpsc"));
    Check(std::find(ids.begin(), ids.end(), "metalfx") == ids.end(), "METALFX", "hidden when unsupported");
#if defined(__APPLE__)
    f.native_upscaler->metalfx = true;
    f.native_upscaler->metalfx_probed = false;
    ids = Ids(f.Row("PM_RxGpuUpsc"));
    Check(std::find(ids.begin(), ids.end(), "metalfx") == ids.end(), "METALFX", "hidden until probed");
#endif
}

void FrameGenerationAndLatency(Fixture& f) {
    for (auto kind : {"none", "reflex", "antilag2"}) for (auto health : {"ok", "paused", "failed"})
        for (bool auto_on : flags) for (bool running : flags) {
            f.F("features.latency.kind", kind);
            f.F("live.latency_health", health);
            f.B("features.latency.auto_on", auto_on);
            f.B("live.frame_generation_running", running);
            f.State("PM_RxFpsCap", !running, running ? " (FRAME GEN)" : "");
            const auto suffix = running ? std::string_view(" (FRAME GEN)") :
                std::string_view(health) == "paused" ? std::string_view(" (PAUSED)") :
                std::string_view(health) == "failed" ? std::string_view(" (NOT WORKING)") :
                std::string_view();
            for (const auto& [row, expected, label] : {
                    std::tuple{"PM_RxGpuReflex", "reflex", "REFLEX"},
                    std::tuple{"PM_RxGpuAntiLag", "antilag2", "ANTI-LAG 2"}}) {
                Check(f.Row(row).IsListed() == (std::string_view(kind) == expected), row, "listed");
                f.State(row, !running, suffix, suffix.empty() ? "" : label);
                f.S("mcla_gpu_low_latency", "auto");
                f.Decodes(row, auto_on ? "on" : "off");
            }
        }
    for (auto chosen : {"off", "fsr31", "dlss"})
        for (bool fsr : flags) for (bool dlss : flags) for (bool applying : flags)
            for (bool restart : flags) for (int multiplier = 2; multiplier <= 4; ++multiplier) {
                f.S("mcla_gpu_frame_generation", chosen);
                f.B("live.fsr_frame_generation_listed", fsr);
                f.B("live.dlss_frame_generation_listed", dlss);
                f.B("features.frame_generation.dlss_after_restart", restart);
                f.B("live.frame_generation_applying", applying);
                f.B("live.frame_generation_multiplier_listed", dlss && multiplier > 2);
                f.N("live.frame_generation_multiplier", multiplier);
                f.N("features.frame_generation.dlss_multiplier_max", multiplier);
                const bool picked_dlss = std::string_view(chosen) == "dlss";
                const bool picked_fsr = std::string_view(chosen) == "fsr31";
                const bool needs_restart = picked_dlss && restart;
                const bool cap_enabled = (picked_dlss && dlss && !restart) || (picked_fsr && fsr);
                f.B("live.frame_generation_choice_available", cap_enabled);
                const auto row = f.Row("PM_RxGpuFrameGen");
                Check(row.IsListed() == (fsr || dlss), "FRAME GENERATION", "listed");
                Check(row.Choices().size() == size_t(1 + (fsr || picked_fsr) + (dlss || picked_dlss)),
                      "FRAME GENERATION", "count");
                f.State("PM_RxGpuFrameGen", true, needs_restart ? " (RESTART)" : applying ? " (APPLYING)" : "",
                        needs_restart || applying ? "FRAME GEN" : "", needs_restart);
                f.State("PM_RxGpuFrameGenMult", picked_dlss);
                Check(f.Row("PM_RxGpuFrameGenMult").Choices().size() == size_t(multiplier - 1), "FRAME GEN MULTIPLIER", "count");
                f.State("PM_RxGpuFrameGenFps", cap_enabled);
                const int shown = picked_dlss ? multiplier : 2;
                f.Label("PM_RxGpuFrameGenFps", "30", "", "30 (" + std::to_string(30 * shown) + " SHOWN)", 30);
                f.N("live.frame_generation_half_display", 116);
                f.Label("PM_RxGpuFrameGenFps", "-1", "", shown == 2 ? "HALF DISPLAY 116" :
                        "1/" + std::to_string(shown) + " DISPLAY 116", -1);
                f.N("live.frame_generation_half_display", 0);
                f.Label("PM_RxGpuFrameGenFps", "-1", "", "USE FPS LIMIT", -1);
            }
    // An installed generator that is not generating rests in menus, whatever else says it is being set up.
    f.S("mcla_gpu_frame_generation", "off");
    f.B("live.frame_generation_resting", true);
    for (bool applying : flags) {
        f.B("live.frame_generation_applying", applying);
        f.State("PM_RxGpuFrameGen", true, " (NOT IN MENUS)", "FRAME GEN");
    }
    f.B("live.frame_generation_applying", false);
    f.B("live.frame_generation_resting", false);
    f.State("PM_RxGpuFrameGen", true);
}

void MetalFxLauncherFrameGeneration(const RuleBook& rules) {
    Fixture f(rules);
    f.F("os.name", "macos");
    f.S("mcla_gpu_frame_generation", "metalfx");
    f.State("PM_RxFpsCap", false, " (FRAME GEN)");
    f.B("live.frame_generation_running", false);
    f.State("PM_RxFpsCap", true);
    f.B("live.frame_generation_running", true);
    f.State("PM_RxFpsCap", false, " (FRAME GEN)");
    f.facts.erase("live.frame_generation_running");
    f.F("os.name", "windows");
    f.State("PM_RxFpsCap", true);
    f.F("os.name", "macos");
    f.S("mcla_gpu_frame_generation", "off");
    f.State("PM_RxFpsCap", true);
}

// The renderer has no HDR output on the Mac: the row can't be turned on there, whatever the settings file says.
void HdrOnTheMac(const RuleBook& rules) {
    Fixture f(rules);
    f.S("mcla_gpu_hdr", "on");
    for (const char* system : {"windows", "linux"}) {
        f.F("os.name", system);
        f.State("PM_RxGpuHdr", true);
        f.State("PM_RxGpuHdrWhite", true);
        f.Decodes("PM_RxGpuHdr", "on");
    }
    f.F("os.name", "macos");
    f.State("PM_RxGpuHdr", false, " (N/A)");
    f.State("PM_RxGpuHdrWhite", false, " (HDR OFF)");
    f.Decodes("PM_RxGpuHdr", "off");
}

// Real Clock beats a held hour, and either one stops the day's own pace.
void TimeOfDayRows(const RuleBook& rules) {
    Fixture f(rules);
    for (bool clock : flags) for (bool hold : flags) {
        f.settings["time_of_day_realtime"] = Value::Bool(clock);
        f.settings["time_of_day_hold"] = Value::Bool(hold);
        f.State("PM_RxTodHold", !clock, clock ? " (REAL CLOCK)" : "");
        f.State("PM_RxTodHour", !clock, clock ? " (REAL CLOCK)" : "");
        f.State("PM_RxTodSpeed", !clock && !hold, clock ? " (REAL CLOCK)" : hold ? " (HOLD TIME)" : "");
    }
}

void XessDisplay(const RuleBook& rules) {
    Fixture f(rules);
    f.S("mcla_gpu_frame_generation", "off");
    f.S("mcla_gpu_low_latency", "off");
    f.settings["mcla_gpu_frame_generation_multiplier"] = Value::Number(4);
    f.B("features.frame_generation.fsr31", false);
    f.B("features.frame_generation.dlss", false);
    f.B("features.latency.xell_listed", false);
    for (bool windows : flags) for (bool d3d12 : flags) for (bool native : flags)
        for (bool fg : flags) for (bool xell : flags) {
            f.F("os.name", windows ? "windows" : "linux");
            f.F("api.name", d3d12 ? "d3d12" : "vulkan");
            f.native = native;
            f.B("features.frame_generation.xess", fg);
            f.B("live.xell_fg", xell); f.B("features.latency.xell_fg", xell);
            const auto ids = Ids(f.Row("PM_RxGpuFrameGen"));
            const bool listed = std::find(ids.begin(), ids.end(), "xess") != ids.end();
            Check(listed == (windows && d3d12 && native && fg && xell), "XeSS FG", "all prerequisites");
        }
    f.native = true;
    f.F("os.name", "windows");
    f.F("api.name", "d3d12");
    f.B("features.frame_generation.xess", true);
    f.B("live.xell_fg", true); f.B("features.latency.xell_fg", true);
    f.S("mcla_gpu_frame_generation", "off");
    f.B("live.xell_display_same", false);
    auto cross = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(cross.begin(), cross.end(), "xess") == cross.end(), "XeSS FG", "cross-adapter hides choice");
    f.S("mcla_gpu_frame_generation", "xess");
    f.State("PM_RxGpuFrameGen", true, " (DISPLAY)", "FRAME GEN");
    f.facts.erase("live.xell_display_same");
    f.State("PM_RxGpuFrameGen", true, " (CHECK)", "FRAME GEN");
    f.B("features.latency.xell_listed", true);
    f.B("features.latency.xell", true);
    f.State("PM_RxGpuXeLL", true, " (CHECK DISPLAY)", "XeLL");
    f.B("features.latency.xell_listed", false);
    f.S("mcla_gpu_frame_generation", "off");
    const auto unknown = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(unknown.begin(), unknown.end(), "xess") != unknown.end(),
          "XeSS FG", "unknown topology permits choice");
    f.B("live.xell_display_same", true);
    f.S("mcla_gpu_frame_generation", "off");
    auto same = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(same.begin(), same.end(), "xess") != same.end(), "XeSS FG", "same-adapter restores choice");
    f.S("mcla_gpu_frame_generation", "xess");
    f.B("features.frame_generation.xess", true);
    f.facts.erase("live.xell_fg"); f.facts.erase("features.latency.xell_fg");
    f.State("PM_RxGpuFrameGen", true, " (CHECKING)", "FRAME GEN");
    f.B("live.xell_fg", false); f.B("features.latency.xell_fg", false);
    f.State("PM_RxGpuFrameGen", true, " (XeLL N/A)", "FRAME GEN");
    f.B("features.frame_generation.xess", false);
    f.facts.erase("live.xell_fg"); f.facts.erase("features.latency.xell_fg");
    f.State("PM_RxGpuFrameGen", true, " (N/A)", "FRAME GEN");
    f.B("features.frame_generation.xess", true);
    f.B("live.xell_fg", true); f.B("features.latency.xell_fg", true);
    // The layout is built only a limited number of times: mode changes may
    // change the choice and its status, but not the rows that hold them.
    f.S("mcla_gpu_frame_generation", "off");
    f.N("features.frame_generation.xess_multiplier_max", 4);
    f.B("features.latency.xell_listed", false);
    f.settings["fullscreen"] = Value::Bool(true);
    f.settings["fullscreen_exclusive"] = Value::Bool(false);
    f.B("os.exclusive_fullscreen", true);
    const bool fg_row = f.Row("PM_RxGpuFrameGen").IsListed();
    const bool mult_row = f.Row("PM_RxGpuFrameGenMult").IsListed();
    const bool xell_row = f.Row("PM_RxGpuXeLL").IsListed();
    f.settings["fullscreen_exclusive"] = Value::Bool(true);
    Check(f.Row("PM_RxGpuFrameGen").IsListed() == fg_row &&
          f.Row("PM_RxGpuFrameGenMult").IsListed() == mult_row &&
          f.Row("PM_RxGpuXeLL").IsListed() == xell_row,
          "XeSS FG", "display mode keeps row set stable");
    f.S("mcla_gpu_frame_generation", "xess");
    f.B("live.frame_generation_applying", true);
    f.State("PM_RxGpuFrameGen", true, " (BORDERLESS)", "FRAME GEN");
    f.B("live.frame_generation_choice_available", true);
    f.State("PM_RxGpuFrameGenFps", false);
    f.facts.erase("live.frame_generation_choice_available");
    f.B("live.frame_generation_running", true);
    f.State("PM_RxGpuFrameGenFps", false);
    f.B("live.frame_generation_choice_available", true);
    f.State("PM_RxGpuFrameGenMult", false);
    {
        const auto row = f.Row("PM_RxGpuFrameGenFps");
        const auto* state = row.State();
        Check(state && (*state)["reason"].value_or(std::string_view{}) ==
                  "XeSS frame generation requires windowed or borderless display.",
              "XeSS FG FPS limit", "exclusive reason");
    }
    {
        const auto row = f.Row("PM_RxGpuFrameGenMult");
        const auto* state = row.State();
        Check(state && (*state)["reason"].value_or(std::string_view{}) ==
                  "XeSS frame generation requires windowed or borderless display.",
              "XeSS FG multiplier", "exclusive reason");
    }
    f.S("mcla_gpu_frame_generation", "dlss");
    f.B("features.frame_generation.dlss", true);
    f.State("PM_RxGpuFrameGenMult", true);
    f.State("PM_RxGpuFrameGenFps", true);
    f.S("mcla_gpu_frame_generation", "off");
    auto exclusive_ids = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(exclusive_ids.begin(), exclusive_ids.end(), "xess") == exclusive_ids.end(), "XeSS FG", "exclusive hides choice");
    f.settings["fullscreen_exclusive"] = Value::Bool(false);
    auto borderless_ids = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(borderless_ids.begin(), borderless_ids.end(), "xess") != borderless_ids.end(), "XeSS FG", "borderless restores choice");
    f.S("mcla_gpu_frame_generation", "xess");
    f.State("PM_RxGpuFrameGenMult", true);
    f.State("PM_RxGpuFrameGenFps", true);
    f.settings["fullscreen"] = Value::Bool(false);
    f.State("PM_RxGpuFrameGenMult", true);
    f.State("PM_RxGpuFrameGenFps", true);
    f.settings["fullscreen"] = Value::Bool(true);
    f.B("live.frame_generation_applying", false);
    f.B("live.frame_generation_running", true);
    f.N("features.frame_generation.xess_multiplier_max", 4);
    f.N("live.xess_multiplier", 3);
    f.Decodes("PM_RxGpuFrameGenMult", "3");
    Check(f.Row("PM_RxGpuFrameGenMult").Choices().size() == 3, "XeSS FG", "multiplier cap");
    f.Label("PM_RxGpuFrameGenFps", "30", "", "30 (90 SHOWN)", 30);
    if (!rules.Row("PM_RxGpuXeLL")) {
        Check(false, "XeLL", "row exists");
        return;
    }
    f.B("features.latency.xell_listed", true);
    f.B("live.xell_required", true);
    Check(f.Row("PM_RxGpuXeLL").IsListed(), "XeLL", "required row listed");
    f.State("PM_RxGpuXeLL", false, " (FRAME GEN)", "XeLL");
    f.Decodes("PM_RxGpuXeLL", "on");
    Check(ValueText(f.Setting("mcla_gpu_low_latency")) == "off", "XeLL", "saved choice kept");
    f.B("live.xell_required", false);
    f.B("features.latency.xell_listed", true);
    f.facts.erase("features.latency.xell");
    f.State("PM_RxGpuXeLL", true, " (CHECKING)", "XeLL");
    f.B("features.latency.xell", false);
    f.State("PM_RxGpuXeLL", false, " (N/A)", "XeLL");
    f.B("features.latency.xell", true);
    f.S("mcla_gpu_low_latency", "auto");
    f.B("features.latency.auto_on", false);
    f.B("live.xell_running", true);
    f.Decodes("PM_RxGpuXeLL", "on");
    f.B("live.xell_running", false);
    f.Decodes("PM_RxGpuXeLL", "off");
}

void XessSrDisplay(const RuleBook& rules) {
    Fixture f(rules);
    f.S("mcla_gpu_upscaler", "off");
    f.S("mcla_gpu_xess_mode", "ultra_quality_plus");
    f.settings["mcla_gpu_fsr"] = Value::Bool(false);
    f.B("features.upscalers.fsr31", false); f.B("features.upscalers.fsr4", false);
    f.F("features.upscalers.dlss", "no");
    for (bool windows : flags) for (bool native : flags) for (bool hdr : flags) for (bool supported : flags)
        for (const auto api : {"d3d12", "vulkan"}) {
            f.F("os.name", windows ? "windows" : "linux"); f.F("api.name", api);
            f.native = native; f.B("live.hdr_active", hdr); f.B("features.upscalers.xess", supported);
            const auto ids = Ids(f.Row("PM_RxGpuUpsc"));
            Check((std::find(ids.begin(), ids.end(), "xess") != ids.end()) ==
                  (windows && native && !hdr && supported), "XeSS SR", "platform and probe eligibility");
        }
    f.native = true; f.F("os.name", "windows"); f.F("api.name", "d3d12"); f.B("live.hdr_active", false);
    f.S("mcla_gpu_upscaler", "xess"); f.facts.erase("features.upscalers.xess");
    f.State("PM_RxGpuUpsc", true, " (CHECKING)");
    f.B("features.upscalers.xess", false); f.F("features.upscalers.xess_reason", "Update the graphics driver");
    f.State("PM_RxGpuUpsc", true, " (DRIVER)");
    f.B("features.upscalers.xess", true); f.F("features.upscalers.xess_reason", "");
    f.facts.erase("live.active_upscaler");
    f.State("PM_RxGpuAa", false, " (XeSS ON)");
    f.F("live.active_upscaler", "off");
    f.State("PM_RxGpuAa", true);
    f.F("live.active_upscaler", "fsr31");
    f.State("PM_RxGpuAa", false, " (FSR 3.1 ON)");
    f.F("live.active_upscaler", "xess");
    f.State("PM_RxGpuAa", false, " (XeSS ON)");
    f.S("mcla_gpu_upscaler", "off");
    f.State("PM_RxGpuAa", false, " (XeSS ON)");
    f.S("mcla_gpu_upscaler", "xess");
    const auto modes = Ids(f.Row("PM_RxGpuUpscMode"));
    Check(modes == (std::vector<std::string>{"native_aa", "ultra_quality_plus", "ultra_quality", "quality",
                                             "balanced", "performance", "ultra_performance"}), "XeSS SR", "seven ordered modes");
    f.facts["features.upscalers.xess_modes_pending"] = Value::List({Value::String("ultra_quality_plus")});
    f.State("PM_RxGpuUpscMode", true, " (CHECKING)", "XeSS MODE");
    f.facts["features.upscalers.xess_modes_pending"] = Value::List({});
    f.facts["features.upscalers.xess_modes_refused"] = Value::List({Value::String("ultra_quality_plus")});
    f.State("PM_RxGpuUpscMode", true, " (N/A)", "XeSS MODE");
    f.Label("PM_RxGpuUpscMode", "ultra_quality_plus", "", "ULTRA QUAL+ (N/A)");
    f.B("live.hdr_active", true);
    f.State("PM_RxGpuUpsc", true, " (HDR)");
}

void XessStaleMachineFacts(const RuleBook& rules) {
    Fixture f(rules);
    f.F("os.name", "windows"); f.F("api.name", "d3d12");
    f.S("mcla_gpu_frame_generation", "xess"); f.S("mcla_gpu_low_latency", "off");
    f.settings["mcla_gpu_frame_generation_multiplier"] = Value::Number(3);
    f.B("features.frame_generation.xess", true); f.B("features.latency.xell_fg", true);
    f.S("mcla_gpu_frame_generation", "off");
    f.B("live.xell_fg", true);
    f.N("features.frame_generation.xess_multiplier_max", 4);
    const bool fg_row = f.Row("PM_RxGpuFrameGen").IsListed();
    const bool mult_row = f.Row("PM_RxGpuFrameGenMult").IsListed();
    const bool xell_row = f.Row("PM_RxGpuXeLL").IsListed();
    f.B("live.xell_fg", false);
    Check(f.Row("PM_RxGpuFrameGen").IsListed() == fg_row &&
          f.Row("PM_RxGpuFrameGenMult").IsListed() == mult_row &&
          f.Row("PM_RxGpuXeLL").IsListed() == xell_row,
          "XeSS FG", "live context failure keeps row set stable");
    f.S("mcla_gpu_frame_generation", "xess");
    f.State("PM_RxGpuFrameGen", true, " (XeLL N/A)", "FRAME GEN");
    f.B("live.xell_fg", true);
    f.B("features.latency.xell_listed", false); f.B("features.frame_generation.xess_running", true);
    Check(!f.Row("PM_RxGpuXeLL").IsListed(), "XeLL", "non-Intel standalone row stays hidden during frame generation");
    f.B("features.latency.xell_required", true); f.B("features.latency.xell_running", true);
    f.N("features.frame_generation.xess_multiplier_max", 4); f.N("features.frame_generation.xess_multiplier", 4);
    f.F("features.latency.xell_reason", "XeLL requires XeSS frame generation on this GPU");
    f.State("PM_RxFpsCap", true);
    f.Decodes("PM_RxGpuFrameGenMult", "3");
    f.Decodes("PM_RxGpuXeLL", "off");
    f.State("PM_RxGpuXeLL", false, " (FG ONLY)", "XeLL");
    f.B("live.frame_generation_running", true);
    f.B("live.xell_required", true); f.B("live.xell_running", true);
    Check(!f.Row("PM_RxGpuXeLL").IsListed(), "XeLL", "a live FG context does not list standalone XeLL on non-Intel");
    f.N("live.xess_multiplier", 2);
    f.State("PM_RxFpsCap", false, " (FRAME GEN)");
    f.Decodes("PM_RxGpuFrameGenMult", "2");
    f.State("PM_RxGpuXeLL", false, " (FRAME GEN)", "XeLL");
    f.Decodes("PM_RxGpuXeLL", "on");
}

void XessHeadlessWindowReason(const RuleBook& rules) {
    Fixture f(rules);
    f.F("os.name", "windows"); f.F("api.name", "d3d12");
    f.S("mcla_gpu_frame_generation", "off");
    f.B("features.frame_generation.fsr31", false); f.B("features.frame_generation.dlss", false);
    f.F("features.frame_generation.xess_reason", "Start the game once to check");
    f.F("features.latency.xell_reason", "Start the game once to check");
    f.B("features.latency.xell_listed", true);
    Check(!f.Row("PM_RxGpuFrameGen").IsListed(), "XeSS headless", "an unknown device verdict does not create a frame generation row");
    f.State("PM_RxGpuXeLL", false, " (CHECK)", "XeLL");
    const auto choices = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(choices.begin(), choices.end(), "xess") == choices.end(),
          "XeSS headless", "an unknown observation does not offer frame generation");
    f.B("live.frame_generation_running", true);
    f.B("live.xell_running", true);
    Check(!f.Row("PM_RxGpuXeLL").State() ||
          (*f.Row("PM_RxGpuXeLL").State())["suffix"].value_or("") != " (CHECK)",
          "XeLL headless", "live game state is not replaced by a headless reason");
}

void XessRetryAndLauncher(const RuleBook& rules) {
    using namespace mcla::gpu::latency;
    XellPacing pacing;
    pacing.Restart();
    XellPacingState state;
    auto context = std::make_shared<int>(1);
    std::shared_ptr<int> retiring;
    const auto refused = pacing.Update(XellMode{true, 1000}, false, XellPacing::Clock::time_point{},
        [] {}, [] {}, [](auto) { return XellPacing::Drain::kReady; }, [](XellMode, bool) { return false; });
    Check(refused == XellPacing::Result::kRefused &&
          RetireUnavailableXell(pacing, state, true, context, false, true, retiring),
          "XeSS retry", "refused XeLL context retires");
    retiring.reset();
    Fixture f(rules);
    f.F("os.name", "windows"); f.F("api.name", "d3d12");
    f.B("features.frame_generation.xess", true);
    f.B("features.latency.xell_fg", true);
    f.B("features.latency.xell_display_same", true);
    f.B("live.xell_fg", false);
    f.S("mcla_gpu_frame_generation", "off");
    auto choices = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(choices.begin(), choices.end(), "xess") != choices.end(),
          "XeSS retry", "verified capability remains offered after XeLL failure");
    f.S("mcla_gpu_frame_generation", "xess");
    int attempts = 0;
    bool active = false;
    Check(EnsureProxyXell(context, active, [&] { ++attempts; return std::make_shared<int>(2); },
                          [] { return true; }, [&] { active = true; }) && attempts == 1 && *context == 2,
          "XeSS retry", "reselection attempts a fresh XeLL context");
    f.S("mcla_gpu_frame_generation", "off");
    choices = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(choices.begin(), choices.end(), "xess") != choices.end(),
          "XeSS retry", "deselection permits another attempt");
    f.facts.erase("live.xell_fg"); f.facts.erase("live.xell_display_same");
    choices = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(choices.begin(), choices.end(), "xess") != choices.end(),
          "XeSS launcher", "probe facts offer a choice without live state");
    f.B("features.latency.xell_display_same", false);
    choices = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(choices.begin(), choices.end(), "xess") == choices.end(),
          "XeSS launcher", "known cross-adapter output refuses choice");
    f.B("features.latency.xell_display_same", true);
    f.B("features.latency.xell_fg", false);
    choices = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(choices.begin(), choices.end(), "xess") == choices.end(),
          "XeSS launcher", "a failed capability probe refuses choice");
}

void XessNativeFacts(const RuleBook& rules) {
    using namespace mcla::gpu;
    using namespace mcla::gpu::latency;
    int old_rows[] = {1}, new_rows[] = {1, 2};
    mcla_menu::MenuRowsLatch<int> latch;
    Check(!latch.Changed(old_rows, 1), "native XeLL", "unbuilt layout");
    Check(!latch.Relayout(old_rows, 1, false, true), "native XeLL", "capture initial layout");
    int count = 0;
    Check(latch.Relayout(new_rows, 2, false, false) && latch.Rows(count) == old_rows && count == 1,
          "native XeLL", "open layout stays stable until rebuild");
    latch.Relayout(new_rows, 2, false, true);
    Check(!latch.Relayout(new_rows, 2, false, false) && latch.Rows(count) == new_rows && count == 2,
          "native XeLL", "rebuilt layout receives XeLL");
    Check(latch.Relayout(new_rows, 2, true, false), "native XeLL", "upscaler layout change retained");
    auto facts = mcla_menu::ReadXessMenuFacts({}, {});
    Check(!facts.fg && !facts.xell_fg && !facts.xell, "native XeSS", "pending is unknown");
    facts = mcla_menu::ReadXessMenuFacts({XessFgReason::kReady, 0, 4, 3, true},
                                        {XellReason::kNeedsFg, true, true, true});
    Check(facts.fg == true && facts.fg_running == true && facts.xell == false && facts.xell_fg == true &&
          facts.xell_required && facts.xell_listed == false, "native XeSS", "effective FG on non-Intel");
    facts = mcla_menu::ReadXessMenuFacts({XessFgReason::kDriver}, {XellReason::kPending, false, false, true});
    Check(facts.fg == false && facts.xell_fg == true && !facts.xell && facts.xell_listed == true,
          "native XeSS", "driver refusal and pending standalone");
    facts = mcla_menu::ReadXessMenuFacts({XessFgReason::kReady}, {XellReason::kFiles});
    Check(facts.fg == true && facts.xell_fg == false && facts.xell == false,
          "native XeSS", "FG probe cannot hide missing XeLL");
    facts = mcla_menu::ReadXessMenuFacts({}, {XellReason::kDisplayUnknown});
    Check(facts.xell == true, "native XeLL", "legacy unknown display remains selectable");
    if (!rules.Row("PM_RxGpuXeLL")) {
        Check(false, "native XeSS", "row exists");
        return;
    }
    Fixture f(rules);
    f.F("os.name", "windows"); f.F("api.name", "d3d12");
    f.S("mcla_gpu_frame_generation", "off"); f.S("mcla_gpu_low_latency", "off");
    f.native_fg = XessFgAvailability{XessFgReason::kReady, 0, 4, 3, true};
    f.native_xell = XellAvailability{XellReason::kNeedsFg, true, true, true, true, true};
    const auto choices = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(choices.begin(), choices.end(), "xess") != choices.end(), "native XeSS", "choice offered");
    f.native_xell->display_same = false;
    const auto wrong_display = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(wrong_display.begin(), wrong_display.end(), "xess") == wrong_display.end(),
          "native XeSS", "cross-adapter topology hides choice");
    f.S("mcla_gpu_frame_generation", "xess");
    f.State("PM_RxGpuFrameGen", true, " (DISPLAY)", "FRAME GEN");
    f.S("mcla_gpu_frame_generation", "off");
    f.native_xell->display_same = true;
    XessFgStatus capability;
    capability.Set(XessFgReason::kReady, 4, 4);
    capability.Set(XessFgReason::kProbing);
    f.native_fg = capability.Read();
    auto during = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(during.begin(), during.end(), "xess") != during.end(), "native XeSS", "attempt keeps capability visible");
    Check(f.Row("PM_RxGpuFrameGenMult").IsListed(), "native XeSS", "attempt keeps multiplier row visible");
    capability.Set(XessFgReason::kMemory);
    f.native_fg = capability.Read();
    auto after_failure = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(after_failure.begin(), after_failure.end(), "xess") != after_failure.end(), "native XeSS", "retry remains offered after memory refusal");
    f.S("mcla_gpu_frame_generation", "xess");
    f.State("PM_RxGpuFrameGen", true, " (NO ROOM)", "FRAME GEN");
    f.S("mcla_gpu_frame_generation", "off");
    f.native_fg = XessFgAvailability{XessFgReason::kReady, 0, 4, 3, true};
    f.State("PM_RxGpuXeLL", false, " (FRAME GEN)", "XeLL");
    f.Decodes("PM_RxGpuXeLL", "on");
    f.native_xell->required = false;
    f.native_xell->running = false;
    for (const auto setting : {"off", "on", "boost", "auto"}) {
        f.S("mcla_gpu_low_latency", setting);
        f.Decodes("PM_RxGpuXeLL", "off");
    }
    f.native_xell->running = true;
    f.Decodes("PM_RxGpuXeLL", "on");
    f.native_xell->running = false;
    f.S("mcla_gpu_low_latency", "off");
    f.State("PM_RxGpuXeLL", false, " (FG ONLY)", "XeLL");
    Check(!f.Row("PM_RxGpuXeLL").IsListed(), "native XeSS", "non-Intel standalone row is hidden without FG");
    f.native_xell->fg_usable = false;
    const auto refused = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(refused.begin(), refused.end(), "xess") != refused.end(), "native XeSS", "stopped context keeps retry choice");
    f.native_xell->fg_capability = false;
    const auto unsupported = Ids(f.Row("PM_RxGpuFrameGen"));
    Check(std::find(unsupported.begin(), unsupported.end(), "xess") == unsupported.end(), "native XeSS", "missing XeLL files hide choice");
    f.native_xell = XellAvailability{XellReason::kDisplay};
    f.State("PM_RxGpuXeLL", false, " (DISPLAY)", "XeLL");
    f.native_xell = XellAvailability{ResolveXellReason(XellReason::kReady, false, false, false)};
    f.S("mcla_gpu_low_latency", "on");
    f.State("PM_RxGpuXeLL", true, " (CHECK DISPLAY)", "XeLL");
    f.Decodes("PM_RxGpuXeLL", "on");
    Fixture launcher(rules);
    launcher.F("gpu.vendor", "intel");
    launcher.B("features.latency.xell", true);
    launcher.B("features.latency.xell_listed", true);
    launcher.facts.erase("live.xell_display_same");
    launcher.S("mcla_gpu_low_latency", "on");
    Check(launcher.Row("PM_RxGpuXeLL").IsListed(), "launcher XeLL", "unknown display offers row");
    launcher.State("PM_RxGpuXeLL", true, " (CHECK DISPLAY)", "XeLL");
    launcher.Decodes("PM_RxGpuXeLL", "on");
    launcher.B("features.latency.xell_display_same", false);
    launcher.State("PM_RxGpuXeLL", false, " (DISPLAY)", "XeLL");
    f.native_fg->reason = XessFgReason::kDriver;
    f.S("mcla_gpu_frame_generation", "xess");
    f.State("PM_RxGpuFrameGen", true, " (DRIVER)", "FRAME GEN");
    f.native_fg->reason = XessFgReason::kProbing;
    f.native_xell = XellAvailability{};
    f.S("mcla_gpu_frame_generation", "xess");
    f.State("PM_RxGpuFrameGen", true, " (CHECKING)", "FRAME GEN");
    f.native_xell = XellAvailability{XellReason::kNeedsFg, false, false, true, true, true};
    f.B("live.frame_generation_applying", true);
    for (const auto failure : {XessProxyFailure::kRebuild, XessProxyFailure::kPresent, XessProxyFailure::kHdr,
                               XessProxyFailure::kSuspend, XessProxyFailure::kPacing, XessProxyFailure::kMultiplier,
                               XessProxyFailure::kProxyLost, XessProxyFailure::kDrain, XessProxyFailure::kInstall,
                               XessProxyFailure::kRecreate}) {
        XessFgStatus status;
        status.Set(XessFgReason::kReady, 4, 4, 2, true);
        status.Refuse(XessProxyFailureReason(failure, false));
        f.native_fg = status.Read();
        f.State("PM_RxGpuFrameGen", true, failure == XessProxyFailure::kPacing ? " (XeLL N/A)" : " (FAILED)", "FRAME GEN");
        Check(!f.native_fg->running, "native XeSS", "refusal stops running");
    }
    f.native_fg->reason = XessFgReason::kDeviceLost;
    f.State("PM_RxGpuFrameGen", true, " (DEVICE LOST)", "FRAME GEN");
}

// Vulkan exposes the same enabled features to the renderer on both platforms.
void VulkanLatency(const RuleBook& rules) {
    namespace latency = mcla::gpu::latency;
    Fixture f(rules);
    f.F("os.name", "linux");
    f.F("api.name", "vulkan");
    f.F("live.latency_health", "ok");
    for (bool nv : flags) for (bool amd : flags) {
        const auto kind = latency::VulkanKind(nv, amd);
        f.F("features.latency.kind", latency::KindFact(kind));
        Check(f.Row("PM_RxGpuReflex").IsListed() == nv, "Vulkan Reflex", "listed");
        Check(f.Row("PM_RxGpuAntiLag").IsListed() == (!nv && amd), "Vulkan Anti-Lag 2", "listed");
        for (bool generated : flags) for (bool default_on : flags) {
            const bool boost = kind == latency::Kind::kReflex;
            Check(latency::ModeWanted("off", default_on, boost, generated).on == generated,
                  "Vulkan latency", "frame generation forces off setting on");
            Check(latency::ModeWanted("auto", default_on, boost, generated).on == (generated || default_on),
                  "Vulkan latency", "auto mode");
            Check(latency::ModeWanted("boost", default_on, boost, generated).boost == nv,
                  "Vulkan latency", "Reflex boost");
        }
    }
}

void CityCoverageWarning(Fixture& f) {
    namespace rt = mcla::gpu::city_rt;
    using enum rt::CoveragePressure;
    constexpr auto row = "PM_RxGpuPreset";
    constexpr auto fact = "live.city_rt_coverage";
    f.F("gpu.rt_tier", "strong");
    f.S("mcla_gpu_preset", "custom");
    f.State(row, true);
    f.F(fact, rt::CoveragePressureName(kBlasCap));
    f.State(row, true, "", "PRESET (CITY RT CAP)");
    f.F(fact, rt::CoveragePressureName(kHitPool));
    f.State(row, true, "", "PRESET (CITY RT POOL)");
    f.F("gpu.vram_warning", "SCL/MSAA");
    f.State(row, true, "", "PRESET (VRAM! {gpu.vram_warning})");
    f.F(fact, rt::CoveragePressureName(kAllocation));
    f.State(row, true, "", "PRESET (CITY RT ALLOC)");
    f.facts.erase("gpu.vram_warning");
    f.State(row, true, "", "PRESET (CITY RT ALLOC)");
    f.facts.erase(fact);
    f.State(row, true);
}

void Denoiser(Fixture& f) {
    namespace rr = mcla::gpu::denoiser;
    namespace rg = mcla::gpu::rayregen;
    constexpr const char* nvidia[] = {"ok", "ok", "making", "restart", "hidden", "unsupported",
                                    "needs_dlss", "needs_setup", "failed", "not_needed"};
    constexpr const char* amd[] = {"ok", "ok", "making", "hidden", "needs_d3d12", "unsupported",
                                 "needs_setup", "failed", "not_needed"};
    static_assert(std::size(nvidia) == rr::kGateCount && std::size(amd) == rg::kGateCount);
    f.F("features.denoiser.vendor", "nvidia");
    for (size_t i = 0; i < std::size(nvidia); ++i) {
        const auto gate = rr::Gate(i);
        f.F("live.denoiser_gate", nvidia[i]);
        f.State("PM_RxGpuDenoiser", rr::RowEnabled(gate), rr::RowSuffix(gate),
                rr::RowSuffix(gate)[0] ? rr::RowLabel(gate) : "", gate == rr::Gate::kRestart);
    }
    f.F("features.denoiser.vendor", "amd");
    for (size_t i = 0; i < std::size(amd); ++i) {
        const auto gate = rg::Gate(i);
        f.F("live.denoiser_gate", amd[i]);
        f.State("PM_RxGpuDenoiser", rg::RowEnabled(gate), rg::RowSuffix(gate), rg::RowLabel(gate));
    }
    f.F("features.denoiser.vendor", "none");
    Check(!f.Row("PM_RxGpuDenoiser").IsListed(), "DENOISER", "listed");

    constexpr auto id = "PM_RxGpuDenoiser";
    f.native = false;
    f.F("features.denoiser.vendor", "nvidia");
    Check(!f.Row(id).IsListed(), "DENOISER", "hidden on Xenia");
    f.native = true;
    f.facts.erase("features.denoiser.vendor");
    f.facts.erase("live.denoiser_gate");
    f.F("gpu.vendor", "intel");
    Check(!f.Row(id).IsListed(), "DENOISER", "hidden on Intel");
    f.F("gpu.vendor", "nvidia");
    Check(!f.Row(id).IsListed(), "DENOISER", "unknown NVIDIA generation");
    f.B("gpu.rtx", false);
    Check(!f.Row(id).IsListed(), "DENOISER", "hidden on GTX");
    f.B("gpu.rtx", true);
    Check(f.Row(id).IsListed(), "DENOISER", "RTX listed by hardware");
    f.F("features.denoiser.dlss_rr", "unsupported");
    f.S("mcla_gpu_upscaler", "off");
    f.State(id, false, " (N/A)", "DLSS RR");
    f.F("features.denoiser.dlss_rr", "after_restart");
    f.F("features.upscalers.dlss", "ready");
    f.S("mcla_gpu_upscaler", "dlss");
    f.settings["mcla_gpu_vendor_denoiser"] = Value::Bool(false);
    f.State(id, true);
    f.settings["mcla_gpu_vendor_denoiser"] = Value::Bool(true);
    f.State(id, true, " (RESTART)", "DLSS RR", true);

    f.F("os.name", "linux");
    f.F("api.name", "vulkan");
    f.F("features.upscalers.dlss", "no");
    Check(f.Row(id).IsListed(), "DENOISER", "RTX listed on Linux");
    f.State(id, false, " (N/A)", "DLSS RR");

    f.F("gpu.vendor", "amd");
    f.F("os.name", "windows");
    Check(!f.Row(id).IsListed(), "DENOISER", "unknown Radeon generation");
    f.B("gpu.rx9000", false);
    Check(!f.Row(id).IsListed(), "DENOISER", "older Radeon");
    f.F("features.denoiser.vendor", "amd");
    Check(!f.Row(id).IsListed(), "DENOISER", "older machine report tagged all Radeon cards as AMD");
    f.facts.erase("features.denoiser.vendor");
    f.B("gpu.rx9000", true);
    f.N("os.build", 19045);
    Check(!f.Row(id).IsListed(), "DENOISER", "Windows 10");
    f.N("os.build", 22000);
    f.F("api.name", "vulkan");
    Check(f.Row(id).IsListed(), "DENOISER", "RX 9000 listed on Windows 11");
    f.State(id, false, " (D3D12 ONLY)", "RAY REGEN");
    f.F("api.name", "d3d12");
    f.State(id, true, "", "AMD FSR RAY REGENERATION");
    f.F("os.name", "linux");
    Check(!f.Row(id).IsListed(), "DENOISER", "native Linux");
}
}  // namespace

int main(int argc, char** argv) {
    const auto file = argc > 1 ? std::filesystem::path(argv[1]) :
        std::filesystem::path(__FILE__).parent_path() / "ui_rules.toml";
    std::ifstream input(file, std::ios::binary);
    if (!input) {
        std::fprintf(stderr, "Cannot open %s\n", file.string().c_str());
        return 1;
    }
    const std::string source{std::istreambuf_iterator<char>(input), {}};
    const RuleBook rules(source);
    Fixture fixture(rules);
    Lighting(fixture);
    Display(fixture);
    Upscaling(fixture);
    MetalFxRows(rules);
    FrameGenerationAndLatency(fixture);
    MetalFxLauncherFrameGeneration(rules);
    HdrOnTheMac(rules);
    TimeOfDayRows(rules);
    XessDisplay(rules);
    XessSrDisplay(rules);
    XessStaleMachineFacts(rules);
    XessHeadlessWindowReason(rules);
    XessRetryAndLauncher(rules);
    XessNativeFacts(rules);
    VulkanLatency(rules);
    Denoiser(fixture);
    CityCoverageWarning(fixture);
    std::printf("pause menu parity: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}

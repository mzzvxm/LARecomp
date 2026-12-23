// Check of which draws may wait in the background for their pipeline whatever the game's rule says (variant_wait.h). A program of its own: it needs no
// renderer, no ReXGlue and no GPU, and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_variant_wait_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_variant_wait_test [<src/gpu folder>]
//
// Standalone: clang++ -std=c++20 -I <repo>/src -I <repo>/src/gpu variant_wait_test.cpp
//
// The checks of the ladder are on the header's model (LadderOf, NextStep); SourceChecks reads Scene::Prepare in scene.cpp and the failure paths in pipelines.cpp (the folder of
// this file, or the one given) and checks they walk the same ladder: every lookup of a key asks through the header, in the order the model has, and a lookup that ended with
// no pipeline (being made, or its build FAILED) takes the next rung through NextStep.

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <string_view>

#include "shaderpack/variant_chain.h"
#include "hdr_tonemap_rules.h"
#include "sync_builds.h"
#include "variant_wait.h"

namespace vw = mcla::gpu::variant_wait;
namespace chain = larecomp::shaderpack::chain;
namespace sp = larecomp::shaderpack;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

// What Pipelines::MaySkip does with the deferral a rung asks (pipelines.cpp): the asker's answer, and a take (sync_builds.h) turns every "pending" into a wait.
// `rule` is the game's rule (Scene::MaySkipForPipeline).
bool MayLeaveOut(vw::Ask ask, bool rule, bool take_active) {
  const bool answer = ask == vw::Ask::kAlways ? true : rule;
  return mcla::gpu::sync_builds::Decide(take_active, answer).may_skip;
}

void TestFallback() {
  Check(!vw::HasFallback(false, false), "the game's own key has no fallback");
  Check(vw::HasFallback(true, false), "a key with the sidecar's planes has one (the draw without them)");
  Check(vw::HasFallback(false, true), "a key with the headlight has one (the draw without it)");
  Check(vw::HasFallback(true, true), "a key with both has one");
  Check(vw::AskFor({false, false}) == vw::Ask::kGameRule, "no extras: the game's rule decides");
  Check(vw::AskFor({true, false}) == vw::Ask::kAlways && vw::AskFor({false, true}) == vw::Ask::kAlways && vw::AskFor({true, true}) == vw::Ask::kAlways,
        "any extra: pending is always the answer");
}

void TestHdrToneMapWords() {
  namespace rules = mcla::gpu::hdr_tonemap_rules;
  const uint32_t curve = chain::SoloWord(sp::kFeatureToneCurve);
  const uint32_t hdr = chain::SoloWord(sp::kFeatureHdrScene);
  Check(rules::AcceptsToneMapWord(0), "the guest tone map remains eligible for HDR");
  Check(rules::AcceptsToneMapWord(curve), "the tone curve remains eligible for HDR");
  Check(!rules::AcceptsToneMapWord(1) && !rules::AcceptsToneMapWord(curve | 1),
        "alpha-tested tone maps are refused");
  Check(!rules::AcceptsToneMapWord(hdr) && !rules::AcceptsToneMapWord(curve | hdr) &&
            !rules::AcceptsToneMapWord(chain::SoloWord(sp::kFeatureBloomGauss)),
        "unrelated or already composed variants are refused");
  Check(rules::FloatToneMapWord(0) == hdr, "the game curve keeps its existing HDR word");
  Check(rules::FloatToneMapWord(curve) == (curve | hdr), "the float redraw keeps the selected curve");
  Check(rules::DrawnToneMapWord(curve, 0) == 0, "a fallback to the game curve uses the game HDR shader");
  Check(rules::DrawnToneMapWord(0, curve) == curve, "a fallback to the prior curve keeps it in HDR");
  Check(rules::DrawnToneMapWord(curve, curve) == curve, "the drawn tone curve is used for HDR");
  Check(rules::DrawnToneMapWord(0, chain::SoloWord(sp::kFeatureHeadlight)) == 0,
        "unrelated fallbacks keep the existing HDR draw key");
  Check(rules::ParseToneCurve("game") == rules::ToneCurve::kGame &&
            rules::ParseToneCurve("unknown") == rules::ToneCurve::kGame,
        "the game and unknown settings keep the guest curve");
  Check(rules::ParseToneCurve("gt7") == rules::ToneCurve::kGt7, "GT7 selects its curve");
  Check(rules::ParseToneCurve("aces") == rules::ToneCurve::kAces, "ACES selects its curve");
  Check(rules::ParseToneCurve("agx") == rules::ToneCurve::kAgx, "AgX selects its curve");
  double grey = -1.0;
  Check(rules::GameCurveMidGrey(1.0, &grey) && std::abs(grey - 0.18) < 1e-12,
        "game white 1 gives the expected neutral grey");
  Check(rules::GameCurveMidGrey(4.0, &grey) && std::abs(grey - 0.15940677966101695) < 1e-12,
        "game white 4 gives the expected neutral grey");
  Check(rules::GameCurveMidGrey(16.0, &grey) && std::abs(grey - 0.15425847457627119) < 1e-12,
        "game white 16 gives the expected neutral grey");
  Check(rules::GameCurveMidGrey(4.0, &grey, 2.0) && std::abs(grey - 0.36 * 1.09 / 1.36) < 1e-12,
        "game grey includes the same draw's brightness key");
  const double previous = grey;
  Check(!rules::GameCurveMidGrey(0.0, &grey) && !rules::GameCurveMidGrey(-1.0, &grey) &&
            !rules::GameCurveMidGrey(std::numeric_limits<double>::infinity(), &grey) &&
            !rules::GameCurveMidGrey(std::numeric_limits<double>::quiet_NaN(), &grey) &&
            !rules::GameCurveMidGrey(1.0, nullptr) && !rules::GameCurveMidGrey(1.0, &grey, 0.0) && grey == previous,
        "invalid white does not produce or overwrite a calibration");
}

void TestToneCurveSwitch() {
  using S = vw::CurveSwitch;
  const auto none = [](uint32_t) { return false; };
  const auto all = [](uint32_t) { return true; };
  const uint32_t tone = chain::SoloWord(sp::kFeatureToneCurve);
  const uint32_t capture = chain::SoloWord(sp::kFeatureToneCapture);
  Check(vw::ToneCaptureWord(false, true, tone, true) == 0 &&
            vw::ToneCaptureWord(true, false, tone, true) == 0,
        "disabled or unsampled capture never requests a pipeline");
  Check(vw::ToneCaptureWord(true, true, 0, false) == capture &&
            vw::ToneCaptureWord(true, true, tone, false) == (capture | tone) &&
            vw::ToneCaptureWord(true, true, tone, true) ==
                (capture | tone | chain::SoloWord(sp::kFeatureHdrScene)) &&
            vw::ToneCaptureWord(true, true, 1, false) == 0,
        "capture duplicates use the drawn curve and HDR composition only");
  const uint32_t other = chain::SoloWord(sp::kFeatureGBuffer);
  const uint32_t combined = chain::Word(chain::FeatureBit(sp::kFeatureToneCurve) |
                                         chain::FeatureBit(sp::kFeatureGBuffer), 1);
  Check(vw::ToneCurveDrawWord(tone, true, none) == tone &&
            vw::ToneCurveDrawWord(tone, false, none) == 0 &&
            vw::ToneCurveDrawWord(combined, false, all) == chain::Word(chain::FeatureBit(sp::kFeatureGBuffer), 1) &&
            vw::ToneCurveDrawWord(combined, false, none) == 1 &&
            vw::ToneCurveDrawWord(other, false, none) == other,
        "unsupported tone draws keep their specialization and available non-tone features");
  Check(vw::ToneCurveSwitch(false, false, true, false) == S::kUnchanged,
        "an unchanged curve does not count as a switch or a fallback");
  Check(vw::ToneCurveSwitch(true, false, false, false) == S::kKeep,
        "an SDR switch keeps the previous curve while the guest pipeline is unavailable");
  Check(vw::ToneCurveSwitch(true, true, false, false) == S::kSwitch,
        "an SDR switch does not wait for an unused float pipeline");
  Check(vw::ToneCurveSwitch(true, false, true, true) == S::kKeep,
        "an HDR switch keeps the previous curve if only the float pipeline is ready");
  Check(vw::ToneCurveSwitch(true, true, true, false) == S::kKeep,
        "an HDR switch keeps the previous curve if only the guest pipeline is ready");
  Check(vw::ToneCurveSwitch(true, true, true, true) == S::kSwitch,
        "an HDR switch takes the requested curve when both pipelines are ready");
  struct State {
    int current = 1, requested = 2;
    int guest = 10, hdr = 20;
    float grey = .1f;
    uint64_t fallbacks = 0;
  } state;
  vw::ApplyToneCurveGrey(state, S::kKeep, true, .2f);
  Check(state.grey == .1f, "a pending switch retains the old grey target");
  vw::ApplyToneCurveGrey(state, S::kSwitch, true, .2f);
  Check(state.grey == .2f, "a completed switch adopts the new grey target");
  vw::ApplyToneCurveGrey(state, S::kUnchanged, false, .3f);
  Check(state.grey == .2f, "failed calibration retains the grey target");
  Check(vw::ApplyToneCurveSwitch(state, true, true, true, false, 30, 40) == S::kKeep &&
            state.current == 1 && state.guest == 10 && state.hdr == 20 && state.fallbacks == 1,
        "a pending float pipeline retains the curve and both old calibration blocks");
  Check(vw::ApplyToneCurveSwitch(state, false, true, true, true, 30, 40) == S::kKeep &&
            state.current == 1 && state.guest == 10 && state.hdr == 20 && state.fallbacks == 2,
        "failed calibration retains the previous draw");
  Check(vw::ApplyToneCurveSwitch(state, true, true, true, true, 30, 40) == S::kSwitch &&
            state.current == 2 && state.guest == 30 && state.hdr == 40 && state.fallbacks == 2,
        "the curve and both calibration blocks switch together");
  state.requested = 0;
  Check(vw::ApplyToneCurveSwitch(state, true, false, true, true, 0, 0) == S::kKeep &&
            state.current == 2 && state.guest == 30 && state.hdr == 40 && state.fallbacks == 3,
        "a switch back to the game keeps the old curve while its guest pipeline builds");

  namespace rules = mcla::gpu::hdr_tonemap_rules;
  Check(rules::ToneViewIndex(rules::kNormalToneMap) == 0 &&
            rules::ToneViewIndex(rules::kFogToneMap) == 1 &&
            rules::ToneViewIndex(rules::kPoliceToneMap) == 2 &&
            rules::ToneViewIndex(0) == rules::kToneViewCount,
        "the three tone-map shaders have separate switch histories");
  const auto curve_word = sp::chain::SoloWord(sp::kFeatureToneCurve);
  for (auto shader : {rules::kFogToneMap, rules::kPoliceToneMap}) {
    Check(!rules::HdrToneMapView(shader, 0), "special views retain the game's HDR fallback");
    for (auto curve : {rules::ToneCurve::kGt7, rules::ToneCurve::kAces, rules::ToneCurve::kAgx}) {
      State view;
      view.current = 0;
      view.requested = int(curve);
      const auto word = [&] { return view.current == 0 ? 0u : curve_word; };
      Check(vw::ApplyToneCurveSwitch(view, true, true, true, false, 30, 40) == S::kKeep &&
                !rules::HdrToneMapView(shader, word()),
            "a pending switch keeps the special view on the game fallback");
      Check(vw::ApplyToneCurveSwitch(view, true, true, true, true, 30, 40) == S::kSwitch &&
                view.current == int(curve) && rules::HdrToneMapView(shader, word()),
            "each ready curve enables special-view HDR");
    }
  }
  Check(rules::HdrToneMapView(rules::kNormalToneMap, 0), "normal game view keeps its HDR path");
}

void TestToneDrawParameters() {
  namespace rules = mcla::gpu::hdr_tonemap_rules;
  namespace pack = sp::variant_pack_detail;
  std::array<uint8_t, 256 * 16> bank{};
  const auto put = [&](size_t reg, float value, size_t component = 0) {
    const uint32_t bits = std::bit_cast<uint32_t>(value);
    for (size_t i = 0; i < 4; ++i) bank[reg * 16 + component * 4 + i] = uint8_t(bits >> (24 - i * 8));
  };
  put(1, 4.0f);
  put(254, 0.45f);
  put(3, 2.0f, 2);
  rules::ToneDrawParameters parameters{};
  const uint32_t registers = pack::ToneRegisters(1, 254, 3);
  float gamma = 0.0f;
  put(70, 0.4f);
  Check(rules::HdrDrawGamma(registers, false, bank, &gamma) && gamma == 0.45f,
        "HDR calibration uses this view's gamma register, not the normal view's");
  Check(rules::HdrDrawGamma(0, true, bank, &gamma) && gamma == 0.4f,
        "legacy normal HDR packs retain their gamma register");
  gamma = 0.3f;
  Check(!rules::HdrDrawGamma(0, false, bank, &gamma) && gamma == 0.3f &&
            !rules::HdrDrawGamma(registers | (1u << 31), false, bank, &gamma) &&
            !rules::HdrDrawGamma(registers, false, std::span(bank).first(32), &gamma) &&
            !rules::HdrDrawGamma(registers, false, bank, nullptr),
        "other views refuse missing, invalid or truncated HDR gamma metadata");
  Check(rules::HdrDrawGamma(0, true, {}, &gamma) && gamma == 1.0f / 2.2f,
        "legacy normal draws preserve the missing bank fallback");
  Check(rules::ToneDrawParametersFromBank(registers, bank, &parameters) &&
            parameters.white_squared == 4.0f && parameters.gamma == 0.45f && parameters.brightness == 2.0f,
        "draw constants use the selected big-endian white, gamma and brightness registers");
  put(0, 16.0f);
  put(255, 0.5f);
  put(255, 0.75f, 2);
  Check(rules::ToneDrawParametersFromBank(pack::ToneRegisters(0, 255, 255), bank, &parameters) &&
            parameters.white_squared == 16.0f && parameters.gamma == 0.5f && parameters.brightness == 0.75f,
        "the first and last registers are available");
  put(254, std::numeric_limits<float>::quiet_NaN());
  Check(rules::HdrDrawGamma(registers, false, bank, &gamma) && gamma == 1.0f / 2.2f,
        "invalid per-view HDR gamma retains the shoulder's fallback");
  Check(rules::ToneDrawParametersFromBank(registers, bank, &parameters) &&
            parameters.gamma == 1.0f / 2.2f,
        "invalid gamma uses the shoulder's existing fallback");
  const auto before = parameters;
  put(3, 0.0f, 2);
  Check(!rules::ToneDrawParametersFromBank(registers, bank, &parameters) && parameters.brightness == before.brightness,
        "invalid brightness does not overwrite the previous draw parameters");
  put(3, 2.0f, 2);
  put(1, 0.0f);
  Check(!rules::ToneDrawParametersFromBank(registers, bank, &parameters) &&
            parameters.white_squared == before.white_squared && parameters.gamma == before.gamma,
        "invalid white does not overwrite the previous draw parameters");
  Check(!rules::ToneDrawParametersFromBank(0, bank, &parameters) &&
            !rules::ToneDrawParametersFromBank(registers | (1u << 31), bank, &parameters) &&
            !rules::ToneDrawParametersFromBank(registers, std::span(bank).first(32), &parameters) &&
            !rules::ToneDrawParametersFromBank(registers, bank, nullptr),
        "missing, malformed and truncated draw metadata is refused");
}

void TestToneCurveConstants() {
  namespace rules = mcla::gpu::hdr_tonemap_rules;
  using C = rules::ToneCurve;
  rules::ToneCurveConstants constants{};
  for (C curve : {C::kGt7, C::kAces, C::kAgx}) {
    Check(rules::MakeToneCurveConstants(curve, 4.0, 4.0, 200.0, &constants) &&
              constants.choice == float(curve) && constants.peak == 4.0f && constants.paper_white == 200.0f &&
              std::isfinite(constants.calibration) && constants.calibration > 0.0f,
          "a supported curve has a finite calibrated HDR constants block");
    rules::ToneCurveConstants brighter{};
    Check(rules::MakeToneCurveConstants(curve, 4.0, 4.0, 200.0, &brighter, 2.0) &&
              brighter.calibration > constants.calibration,
          "each curve calibrates against the draw's brightness key");
  }
  Check(rules::MakeToneCurveConstants(C::kAces, 1.0, 1.0, 100.0, &constants) &&
            std::abs(constants.calibration - 0.18f) < 1e-6f && constants.peak == 1.0f && constants.paper_white == 100.0f,
        "ACES block retains the grey calibrated from that draw's white");
  const auto before = constants;
  rules::ToneCurveConstants next{};
  Check(rules::MakeToneCurveConstants(C::kAces, 4.0, 1.0, 100.0, &next) &&
            next.calibration < before.calibration && constants.calibration == before.calibration,
        "a pending switch can retain the old grey after the guest white changes");
  const double nan = std::numeric_limits<double>::quiet_NaN();
  Check(!rules::MakeToneCurveConstants(C::kGame, 1.0, 1.0, 100.0, &constants) &&
            !rules::MakeToneCurveConstants(static_cast<C>(4), 1.0, 1.0, 100.0, &constants) &&
            !rules::MakeToneCurveConstants(C::kGt7, 0.0, 1.0, 100.0, &constants) &&
            !rules::MakeToneCurveConstants(C::kGt7, 1.0, 0.0, 100.0, &constants) &&
            !rules::MakeToneCurveConstants(C::kGt7, 1.0, 1.0, nan, &constants) &&
            !rules::MakeToneCurveConstants(C::kGt7, 1.0, 1e300, 100.0, &constants) &&
            !rules::MakeToneCurveConstants(C::kGt7, 1.0, 1.0, 1e300, &constants) &&
            !rules::MakeToneCurveConstants(C::kGt7, 1.0, 0.1, 100.0, &constants) &&
            !rules::MakeToneCurveConstants(C::kGt7, 1.0, 1.0, 100.0, nullptr) &&
            constants.choice == before.choice && constants.peak == before.peak &&
            constants.paper_white == before.paper_white && constants.calibration == before.calibration,
        "invalid or impossible calibration leaves the old constants unchanged");
  const double near_peak = 0.99999;
  const double exposure = rules::Gt7Exposure(near_peak, 1.0, 100.0);
  constexpr double shoulder_k = (0.444 - 1.0) / (0.25 - 1.0);
  const double mapped = 0.444 + shoulder_k - shoulder_k * std::exp((0.444 - 0.18 * exposure) / shoulder_k);
  Check(std::abs(mapped - near_peak) < 1e-10,
        "GT7 calibration brackets grey close to the display peak");
}

void TestIdentityBloom() {
  const uint32_t feature = chain::FeatureBit(sp::kFeatureBloomGauss);
  for (uint32_t spec : {0u, 1u}) {
    const uint32_t bloom = chain::Word(feature, spec);
    const uint32_t other = chain::Word(chain::FeatureBit(sp::kFeatureLuminanceScale), spec);
    const uint32_t composed = chain::Word(feature | chain::FeatureBit(sp::kFeatureHeadlight), spec);
    Check(vw::BloomWord(bloom, true, true) == spec, "native-scale bloom keeps the guest specialization");
    Check(vw::BloomWord(bloom, false, true) == bloom, "scaled bloom keeps the fix");
    Check(vw::BloomWord(bloom, true, false) == bloom, "the A/B arm keeps native-scale bloom");
    Check(vw::BloomWord(other, true, true) == other, "the source scale of exposure is independent");
    Check(vw::BloomWord(composed, true, true) == composed, "other features survive in composed words");
  }
}

void TestUiSharpFallback() {
  const uint32_t feature = chain::FeatureBit(sp::kFeatureUiSharp);
  for (uint32_t spec : {0u, 1u}) {
    Check(vw::CanUseUiSharpFallback(chain::Word(feature, spec), false), "both UI specializations may use a matching guest pipeline");
    Check(!vw::CanUseUiSharpFallback(chain::Word(feature, spec), true), "an attached plane must keep its existing fallback ladder");
    Check(!vw::CanUseUiSharpFallback(spec, false), "a guest draw without the optional shader stays mandatory where required");
    Check(!vw::CanUseUiSharpFallback(chain::Word(feature | chain::FeatureBit(sp::kFeatureHeadlight), spec), false),
          "a composed word cannot fall back by stripping UI sharpening alone");
  }
}

// The case the runs showed: a lit world draw writes the stencil, the game's rule says no, and the draw has the headlight and/or the planes.
void TestTheStencilWritingLitDraw() {
  const bool rule = false;  // Scene::MaySkipForPipeline on a stencil-writing draw (and on a 1-sample one)
  const vw::Ladder both = vw::LadderOf({true, true});
  Check(both.count == 3, "planes + headlight: three rungs");
  Check(MayLeaveOut(both.rungs[0].ask, rule, false), "full key: made in the background although the rule refuses (the first night, the G-buffer's first frames)");
  Check(MayLeaveOut(both.rungs[1].ask, rule, false), "the draw's own key still has the headlight: also in the background");
  Check(!MayLeaveOut(both.rungs[2].ask, rule, false), "the game's own shader keeps the game's rule: a stencil writer is not left out");
  // a take (capture mode) never leaves a draw out and waits for each pipeline, as before: the rung's answer does not matter
  for (const vw::Rung& r : both.rungs) {
    Check(!MayLeaveOut(r.ask, rule, true) && !MayLeaveOut(r.ask, true, true), "a take: nothing is left out on any rung");
  }
}

void TestLadders() {
  struct Case {
    vw::Extras full;
    size_t rungs;
    bool asks[3];  // true: kAlways
  };
  const Case cases[] = {
      {{false, false}, 1, {false, false, false}},
      {{true, false}, 2, {true, false, false}},
      {{false, true}, 2, {true, false, false}},
      {{true, true}, 3, {true, true, false}},
  };
  for (const Case& c : cases) {
    const vw::Ladder ladder = vw::LadderOf(c.full);
    bool ok = ladder.count == c.rungs;
    for (size_t i = 0; ok && i < ladder.count; ++i) {
      ok = (ladder.rungs[i].ask == vw::Ask::kAlways) == c.asks[i];
    }
    Check(ok, std::string("ladder of planes ") + (c.full.planes ? "yes" : "no") + ", headlight " + (c.full.headlight ? "yes" : "no") + ": " + std::to_string(c.rungs) + " rungs, only the last asks the game's rule");
    // the last rung never has an extra, and every rung above it has one
    Check(!vw::HasFallback(ladder.rungs[ladder.count - 1].extras), "the last rung is the game's own shader");
    bool above = true;
    for (size_t i = 0; i + 1 < ladder.count; ++i) {
      above = above && vw::HasFallback(ladder.rungs[i].extras);
    }
    Check(above, "every rung above the last has a fallback");
  }
  // the planes go before the headlight (the draw's own key still has the headlight)
  const vw::Ladder both = vw::LadderOf({true, true});
  Check(both.rungs[1].extras.headlight && !both.rungs[1].extras.planes, "second rung of planes + headlight: no planes, headlight kept");
  Check(!both.rungs[2].extras.headlight && !both.rungs[2].extras.planes, "third rung: neither");
  const vw::Ladder road = vw::LadderOf({true, true, true});
  Check(road.count == 4 && road.rungs[0].extras.planes && !road.rungs[1].extras.planes &&
            road.rungs[1].extras.road_variant && !road.rungs[2].extras.road_variant &&
            road.rungs[2].extras.headlight && road.rungs[3].ask == vw::Ask::kGameRule,
        "road pipeline fallback keeps the headlight");
  Check(vw::NextStep({false, false, true}, false, false) == vw::Next::kFallBack &&
            vw::NextStep({false, false, true}, false, true) == vw::Next::kFallBack,
        "a standalone road variant falls back whether pending or failed");
  const uint32_t road_and_light = chain::Word(chain::FeatureBit(sp::kFeatureRoadMirrorBlur) | chain::FeatureBit(sp::kFeatureHeadlight), 1);
  const uint32_t headlight_twin = chain::Word(chain::FeatureBit(sp::kFeatureHeadlight), 1);
  Check(vw::RoadFeature(road_and_light) == sp::kFeatureRoadMirrorBlur && vw::RoadFeature(headlight_twin) == chain::kNoFeature &&
            vw::WordWithoutFeature(road_and_light, sp::kFeatureRoadMirrorBlur, [&](uint32_t word) { return word == headlight_twin; }) == headlight_twin,
        "removing the blur preserves the headlight and alpha test when the pack has that word");
  const uint32_t glow = chain::Word(chain::FeatureBit(sp::kFeatureGlowNeutral), 1);
  const uint32_t glow_feature = vw::RoadFeature(glow);
  Check(glow_feature == sp::kFeatureGlowNeutral &&
            vw::WordWithoutFeature(glow, glow_feature, [](uint32_t) { return false; }) == 1,
        "the reflected glow falls back to the game's shader with the same alpha test");
}

void TestWordWithoutHeadlight() {
  const uint32_t headlight = chain::SoloWord(sp::kFeatureHeadlight);                                       // 1024
  const uint32_t headlight_alpha = chain::Word(chain::FeatureBit(sp::kFeatureHeadlight), 1);               // 1025
  const uint32_t composed = chain::Word(chain::FeatureBit(sp::kFeatureHeadlight) | chain::FeatureBit(sp::kFeatureGBuffer));  // 3072
  const uint32_t gbuffer = chain::SoloWord(sp::kFeatureGBuffer);                                           // 2048
  const auto none = [](uint32_t) { return false; };
  const auto all = [](uint32_t) { return true; };
  Check(headlight == 1024 && headlight_alpha == 1025 && composed == 3072 && gbuffer == 2048, "the words the logs and the starter list name (1024, 1025, 3072, 2048)");
  Check(vw::HasHeadlight(headlight) && vw::HasHeadlight(headlight_alpha) && vw::HasHeadlight(composed), "the headlight words have the headlight");
  Check(!vw::HasHeadlight(gbuffer) && !vw::HasHeadlight(0) && !vw::HasHeadlight(1), "the G-buffer's word and the game's own have none");
  Check(vw::WordWithoutHeadlight(headlight, none) == 0, "headlight alone: the game's own shader");
  Check(vw::WordWithoutHeadlight(headlight_alpha, none) == 1, "its alpha test twin: the game's own alpha test shader (spec 1)");
  Check(vw::WordWithoutHeadlight(composed, all) == gbuffer, "headlight + G-buffer: the G-buffer's word when the pack has it");
  Check(vw::WordWithoutHeadlight(composed, none) == 0, "headlight + G-buffer: the game's own shader when the pack lacks the G-buffer's alone");
  Check(vw::WordWithoutHeadlight(chain::Word(chain::FeatureBit(sp::kFeatureHeadlight) | chain::FeatureBit(sp::kFeatureGBuffer), 1), none) == 1,
        "composed alpha test twin: the spec bit stays");
  // a word the pack must have is asked for by its own number
  std::set<uint32_t> asked;
  vw::WordWithoutHeadlight(composed, [&](uint32_t w) {
    asked.insert(w);
    return true;
  });
  Check(asked.size() == 1 && *asked.begin() == gbuffer, "the pack is asked for the word that is left, once");
  // a word that has no headlight is not changed
  Check(vw::WordWithoutHeadlight(gbuffer, all) == gbuffer && vw::WordWithoutHeadlight(0, none) == 0, "no headlight: the word is the same");
}

// How one lookup ended, as Scene::Prepare sees it: the pipeline, "being made", or a failed build (null and not pending).
enum class Result : uint8_t { kReady, kPending, kFailed };

// The walk Scene::Prepare does down the ladder of a draw whose full key has `full` extras; `results[i]` is how the lookup of rung i ends. What comes out: the rung the draw is
// drawn with (-1: none) and how it ends when no rung gave a pipeline (kWait: left out for now, kDrop: skipped for good).
struct Walked {
  int drawn_with = -1;
  vw::Next end = vw::Next::kDraw;
};
Walked Walk(const vw::Extras& full, const Result (&results)[3]) {
  const vw::Ladder ladder = vw::LadderOf(full);
  Walked out;
  for (size_t i = 0; i < ladder.count; ++i) {
    const vw::Next step = vw::NextStep(ladder.rungs[i].extras, results[i] == Result::kReady, results[i] == Result::kPending);
    out.end = step;
    if (step == vw::Next::kDraw) {
      out.drawn_with = int(i);
      return out;
    }
    if (step != vw::Next::kFallBack) {
      return out;
    }
  }
  return out;
}

void TestNextStep() {
  // The decision for one lookup.
  for (bool planes : {false, true}) {
    for (bool headlight : {false, true}) {
      const vw::Extras e{planes, headlight};
      const bool fb = vw::HasFallback(e);
      const std::string name = std::string("planes ") + (planes ? "yes" : "no") + ", headlight " + (headlight ? "yes" : "no");
      Check(vw::NextStep(e, true, false) == vw::Next::kDraw && vw::NextStep(e, true, true) == vw::Next::kDraw, name + ": a pipeline that is there is drawn with");
      Check(vw::NextStep(e, false, true) == (fb ? vw::Next::kFallBack : vw::Next::kWait), name + ": being made: the rung below, or left out for now when there is none");
      Check(vw::NextStep(e, false, false) == (fb ? vw::Next::kFallBack : vw::Next::kDrop),
            name + ": its build FAILED: the rung below, and the draw is dropped only when there is none (the game's own key)");
    }
  }
  // Every ladder and every outcome of its lookups. The first rung that has a pipeline draws; with none, the game's own key (the last rung) decides: being made leaves the draw
  // out for now, a failure drops it. A variant that failed or is being made never decides.
  size_t cases = 0;
  size_t bad = 0;
  const Result all[] = {Result::kReady, Result::kPending, Result::kFailed};
  for (bool planes : {false, true}) {
    for (bool headlight : {false, true}) {
      const vw::Extras full{planes, headlight};
      const size_t last = vw::LadderOf(full).count - 1;
      for (Result a : all) {
        for (Result b : all) {
          for (Result c : all) {
            const Result results[3] = {a, b, c};
            const Walked w = Walk(full, results);
            ++cases;
            int first_ready = -1;
            for (size_t i = 0; i <= last && first_ready < 0; ++i) {
              if (results[i] == Result::kReady) first_ready = int(i);
            }
            if (first_ready >= 0) {
              bad += !(w.drawn_with == first_ready && w.end == vw::Next::kDraw);
            } else if (results[last] == Result::kFailed) {
              bad += !(w.drawn_with < 0 && w.end == vw::Next::kDrop);
            } else {
              bad += !(w.drawn_with < 0 && w.end == vw::Next::kWait);
            }
          }
        }
      }
    }
  }
  Check(bad == 0 && cases == 4 * 27, "every ladder and every outcome of its lookups: the first rung with a pipeline draws, a variant that failed or is being made falls to the next, "
                                     "the draw is dropped only when the game's own key failed (" + std::to_string(cases) + " cases, " + std::to_string(bad) + " wrong)");
  // The case the stall review found: both variants failed, the game's own pipeline is there: it draws (before, the draw was left out for the whole session).
  const Result failed_variants[3] = {Result::kFailed, Result::kFailed, Result::kReady};
  const Walked a = Walk({true, true}, failed_variants);
  Check(a.drawn_with == 2 && a.end == vw::Next::kDraw, "planes + headlight both failed: the game's own pipeline draws");
  const Result mixed[3] = {Result::kFailed, Result::kReady, Result::kReady};
  Check(Walk({true, true}, mixed).drawn_with == 1, "the planes' variant failed, the key with the headlight is there: the draw takes it");
  const Result game_failed[3] = {Result::kFailed, Result::kFailed, Result::kFailed};
  Check(Walk({true, true}, game_failed).end == vw::Next::kDrop && Walk({false, false}, game_failed).end == vw::Next::kDrop, "the game's own key failing too: the draw is skipped");
}

std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

size_t Count(const std::string& text, const std::string& what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) {
    ++n;
  }
  return n;
}

// Which vertex word a reflection draw takes (shaderpack/variants/reflect_marker.h).
void TestReflectMarkerWord() {
  const uint32_t marker = chain::Word(chain::FeatureBit(sp::kFeatureReflectMarker));
  const auto has = [](uint32_t) { return true; };
  const auto none = [](uint32_t) { return false; };
  Check(vw::ReflectMarkerDrawWord(0, true, has) == marker, "a reflection vertex shader takes the marker's word");
  Check(vw::ReflectMarkerDrawWord(1, true, has) == (marker | 1u), "and keeps its packed normal spec variant");
  Check(vw::ReflectMarkerDrawWord(1, false, has) == 1u, "the switch off keeps the game's own vertex shader");
  Check(vw::ReflectMarkerDrawWord(1, true, none) == 1u, "a pack without the variant keeps the game's own vertex shader");
  const uint32_t other = chain::Word(chain::FeatureBit(sp::kFeatureGBufferVs));
  Check(vw::ReflectMarkerDrawWord(other, true, has) == other, "a word that has another vertex stage is left as it is");
}

// Scene::Prepare walks the ladder by hand (three lookups of the pipeline, each asking through variant_wait::AskFor): a fourth lookup that asks the game's rule alone, or a
// rung moved, would bring the render thread's builds back without any check above noticing.
void SourceChecks(const std::string& gpu) {
  const std::string scene = ReadFile(gpu + "/scene.cpp");
  Check(!scene.empty(), "scene.cpp is readable in " + gpu);
  const size_t begin = scene.find("const SkipAsk ask{this, &d};");
  const size_t end = scene.find("pipeline_memo_key_ = pipeline_key;", begin);
  Check(begin != std::string::npos && end != std::string::npos && begin < end, "Scene::Prepare's lookup of the pipeline is where the check expects it");
  if (begin == std::string::npos || end == std::string::npos || begin >= end) {
    return;
  }
  const std::string lookup = scene.substr(begin, end - begin);
  Check(scene.find("#include \"variant_wait.h\"") != std::string::npos, "scene.cpp includes variant_wait.h");
  Check(Count(lookup, "pipelines_->Get(") == 5, "the ladder has five lookups including the road blur and reflection vertex fallbacks");
  Check(Count(lookup, "pipelines_->Get(pipeline_key, inputs, ask_for(pipeline_key), &pending)") == 5, "every lookup uses ask_for");
  // A lookup that ended with no pipeline takes the rung below when it was being made OR when its build failed: the rungs' conditions go through NextStep, none looks at `pending` alone.
  Check(lookup.find("const auto falls_back = [&]() { return variant_wait::NextStep(extras_of(pipeline_key), d.pipeline != nullptr, pending) == variant_wait::Next::kFallBack; };") != std::string::npos,
        "the rungs ask variant_wait::NextStep whether the lookup that just ended falls back (being made, or a failed build)");
  Check(Count(lookup, "falls_back()") == 3 && Count(lookup, "!d.pipeline && pending") == 0, "the fallback rungs handle pending and failed pipelines");
  Check(Count(lookup, "pipelines_->NoteVariantFailedDraw();") == 4, "a draw that fell back because the build failed is counted at every rung");
  Check(lookup.find("if (!d.pipeline && chain::HasFeature(pipeline_key.vs_variant, marker_feature)) {") != std::string::npos &&
            lookup.find("pipeline_key.vs_variant = chain::SpecOf(pipeline_key.vs_variant);") != std::string::npos &&
            lookup.find("if (chain::HasFeature(key.vs_variant, marker_feature)) {") != std::string::npos,
        "a reflection vertex word without a pipeline yet draws with the game's own vertex shader, and never makes the render thread wait");
  Check(scene.find("pipeline_memo_ = d.pipeline;\n    } else if (pending) {", begin) != std::string::npos,
        "after the last rung only a build under way leaves the draw out for now (a failure of the game's own key is Skip::kPipeline)");
  Check(Count(lookup, "&deferral") == 1 && lookup.find("? &waits : &deferral;") != std::string::npos, "the game's rule is used in one place: ask_for's answer for a key with no extra");
  Check(lookup.find("const Deferral waits{&Scene::AlwaysMaySkip, nullptr, sync_builds::Kind::kGuestDraw, true};") != std::string::npos,
        "the deferral of a key with a fallback always says pending, counts as a guest draw and says it has a fallback (a failed build is final for it)");
  Check(lookup.find("variant_wait::CanUseUiSharpFallback(key.ps_variant, d.gbuffer_attached)") != std::string::npos &&
            lookup.find("larecomp::settings::mcla_gpu_ui_sharp_background.Get()") != std::string::npos &&
            lookup.find("ui_fallback.key = key;\n        ui_fallback.key.ps_variant = chain::SpecOf(key.ps_variant);") != std::string::npos &&
            lookup.find("return &ui_deferral;") != std::string::npos,
        "the UI fallback requires the switch and changes only the pixel word, preserving alpha specialization");
  Check(lookup.find("if (ui_fallback.used)") < lookup.find("pipeline_key = ui_fallback.key;") &&
            lookup.find("pipeline_key = ui_fallback.key;") < lookup.find("} else if (d.pipeline) {"),
        "the fallback uses the guest constants and leaves the original pipeline out of the draw memo");
  Check(lookup.find("variant_wait::Extras{d.gbuffer_attached, variant_wait::HasHeadlight(key.ps_variant),") != std::string::npos &&
            lookup.find("variant_wait::RoadFeature(key.ps_variant) != chain::kNoFeature") != std::string::npos &&
            lookup.find("variant_wait::AskFor(extras_of(key)) == variant_wait::Ask::kAlways") != std::string::npos,
        "ask_for reads the planes and pixel features of the key being requested");
  const size_t first = lookup.find("pipelines_->Get(");
  const size_t planes = lookup.find("if (falls_back() && d.gbuffer_attached) {");
  const size_t road = lookup.find("if (falls_back() && road_feature != chain::kNoFeature) {");
  const size_t headlight = lookup.find("if (falls_back() && variant_wait::HasHeadlight(pipeline_key.ps_variant)) {");
  Check(headlight != std::string::npos && first < planes && planes < road && road < headlight,
        "the ladder tries the full key, then removes planes, the road variant and headlight in order");
  Check(lookup.find("variant_wait::WordWithoutFeature(pipeline_key.ps_variant, road_feature,") != std::string::npos,
        "the road variant's fallback strips the feature carried by its word");
  const size_t glow_start = scene.find("constexpr uint32_t glow_feature");
  if (glow_start != std::string::npos && glow_start < begin) {
    const auto select_glow = std::string_view(scene).substr(glow_start, begin - glow_start);
    Check(select_glow.find("mcla_gpu_glow_neutral.Get()") != std::string_view::npos &&
              select_glow.find("== SideView::kReflection") != std::string_view::npos &&
              select_glow.find("std::has_single_bit(d.ps->texture_fetch_mask)") != std::string_view::npos &&
              select_glow.find("fetch.format == xe::TextureFormat::k_DXT1") != std::string_view::npos,
          "the live glow fix is scoped to one BC1 fetch in the road reflection view");
    Check(select_glow.find("chain::SpecOf(pipeline_key.ps_variant)") != std::string_view::npos &&
              select_glow.find("d.ps->HasWord(word)") != std::string_view::npos,
          "the draw selects only an available variant with matching alpha-test state");
  } else {
    Check(false, "the reflected glow word is selected before the pipeline lookup");
  }
  Check(lookup.find("variant_wait::WordWithoutHeadlight(pipeline_key.ps_variant,") != std::string::npos, "the headlight's fallback takes the word the header names");
  // Without this a pack with the variant is never drawn with it, and only a picture would show it.
  const size_t marker = scene.find("pipeline_key.vs_variant = variant_wait::ReflectMarkerDrawWord(pipeline_key.vs_variant, larecomp::settings::mcla_gpu_reflection_marker.Get(),");
  Check(marker != std::string::npos && marker < begin, "a draw is given the reflection marker's vertex word before the pipeline lookup");
  const std::string variants = ReadFile(gpu + "/../shaderpack/variant_pack.cpp");
  Check(variants.find("\n  variants.push_back(MakeReflectMarkerVariant());") != std::string::npos, "the build's variants include the reflection marker");
  Check(scene.find("variant pipelines failed {} (draws that fell back {})") != std::string::npos && scene.find("ps.variant_failed, ps.variant_fallback_draws") != std::string::npos,
        "the scene interval line counts the variant builds that failed and the draws that took the game's own pipeline");

  // Pipelines: every path that ends a build with no pipeline books it through LogFailure with whether the asker has a fallback, so the books, the log and the answer agree.
  const std::string pipelines = ReadFile(gpu + "/pipelines.cpp");
  Check(!pipelines.empty(), "pipelines.cpp is readable in " + gpu);
  Check(Count(pipelines, "LogFailure(") == 4, "LogFailure books every failed build: its definition and three calls (the render thread's build, an adopted request, a precache entry)");
  Check(pipelines.find("LogFailure(key, vs_result, ps_result, miss.HasFallback());") != std::string::npos,
        "the render thread's build reports a failure with whether the draw has a fallback");
  Check(pipelines.find("LogFailure(key, vs_result, ps_result, r.fallback);") != std::string::npos, "an adopted background request reports it with what its asker said");
  Check(pipelines.find("LogFailure(key, p.vs_result, p.ps_result, true);") != std::string::npos && pipelines.find("p.vs_result = vs_result;") != std::string::npos,
        "a precache entry that failed on a worker keeps its error and is reported, not made again, for a draw that has a fallback");
  Check(pipelines.find("if (fallback) {") != std::string::npos && pipelines.find("++stats_.variant_failed;") != std::string::npos, "a failed key with a fallback is logged once and counted");
  Check(pipelines.find("miss.ready_fallback = fallback != nullptr;") != std::string::npos &&
            pipelines.find("if (miss.ready_fallback)") != std::string::npos,
        "the UI variant is eligible to defer only after an original pipeline is found");
  Check(pipelines.find("if (!deferral || !deferral->ready_fallback || sync_builds::CaptureActive())") != std::string::npos &&
            pipelines.find("const auto alias = aliases_.find(key);\n  return alias != aliases_.end() ? alias->second : nullptr;") != std::string::npos,
        "captures use the exact pipeline and the UI fallback lookup only reads already adopted pipelines");
  Check(pipelines.find("used->second.UsedIn(frame_)") != std::string::npos &&
            pipelines.find("NoteReadyFallback(key, *deferral->ready_fallback, true);") != std::string::npos,
        "each key that fell back while pending stays on the same pipeline for that guest frame");
}

}  // namespace

int main(int argc, char** argv) {
  std::string gpu = argc > 1 ? argv[1] : std::string();
  if (gpu.empty()) {
    std::string here = __FILE__;
    for (char& c : here) {
      if (c == '\\') c = '/';
    }
    const size_t slash = here.rfind('/');
    gpu = slash == std::string::npos ? std::string(".") : here.substr(0, slash);
  }
  TestFallback();
  TestHdrToneMapWords();
  TestToneCurveSwitch();
  TestToneDrawParameters();
  TestToneCurveConstants();
  TestIdentityBloom();
  TestUiSharpFallback();
  TestTheStencilWritingLitDraw();
  TestLadders();
  TestWordWithoutHeadlight();
  TestReflectMarkerWord();
  TestNextStep();
  SourceChecks(gpu);
  std::printf("variant_wait_test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}

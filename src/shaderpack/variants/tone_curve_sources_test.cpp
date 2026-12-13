#include "shaderpack/variants/tone_curve_sources.h"
#include "shaderpack/variants/tone_curve_preamble.h"
#include "shaderpack/variants/tone_curve_normal.h"
#include "shaderpack/variants/tone_curve_registers.h"
#include "shaderpack/variants/hdr_scene_views.h"
#include "shaderpack/variants/tone_capture.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

int main(int argc, char** argv) {
  using larecomp::shaderpack::FlattenToneCurveSources;
  const std::string selector = "start\r\n#include \"tone_curve_gt7.hlsli\"\r\n"
      "#include \"tone_curve_aces.hlsli\"\r\n#include \"tone_curve_agx.hlsli\"\r\nend\r\n";
  unsigned checks = 0, failed = 0;
  const auto check = [&](bool ok, const char* name) {
    ++checks;
    if (!ok) { ++failed; std::printf("FAIL: %s\n", name); }
  };
  std::string output, error;
  check(FlattenToneCurveSources(selector, "gt7\r\n", "aces\n", "agx\r", &output, &error), "complete sources");
  check(output == "start\ngt7\n\naces\n\nagx\n\nend\n" && error.empty(), "order and normalized newlines");
  const std::string original = output;
  check(FlattenToneCurveSources(selector, "gt7 changed\n", "aces\n", "agx\n", &output, &error) && output != original,
        "changed GT7 source changes output");
  check(FlattenToneCurveSources(selector, "gt7\n", "aces changed\n", "agx\n", &output, &error) && output != original,
        "changed ACES source changes output");
  check(FlattenToneCurveSources(selector, "gt7\n", "aces\n", "agx changed\n", &output, &error) && output != original,
        "changed AgX source changes output");
  check(FlattenToneCurveSources(selector + "changed", "gt7\n", "aces\n", "agx\n", &output, &error) && output != original,
        "changed selector changes output");
  check(!FlattenToneCurveSources(selector, "", "aces", "agx", &output, &error) && output.empty() && !error.empty(),
        "missing source");
  check(!FlattenToneCurveSources("start", "gt7", "aces", "agx", &output, &error) && output.empty(), "missing anchor");
  check(!FlattenToneCurveSources(selector + "#include \"tone_curve_gt7.hlsli\"", "gt7", "aces", "agx", &output, &error),
        "duplicate anchor");
  check(!FlattenToneCurveSources(selector, "#include \"unresolved.hlsli\"", "aces", "agx", &output, &error),
        "unresolved nested include");
  // Synthetic declarations and entry point: no game shader is needed.
  const std::string standin =
      "#define g_InvResolutionScale vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 592)\n"
      "float2 g_InvResolutionScale : packoffset(c37.x);\n"
      "#ifndef __spirv__\n[shader(\"pixel\")]\n#endif\nvoid main() {}\n";
  const std::string curve = "float3 SelectToneCurve(float3 x) { return x; }\n";
  namespace sp = larecomp::shaderpack;
  namespace chain = sp::chain;
  const auto solo = sp::InsertToneCurvePreamble(standin, curve, sp::SoloContext(sp::kFeatureToneCurve));
  check(solo.ok && solo.hlsl.find("g_ToneCurve : packoffset(c38)") != std::string::npos &&
        solo.hlsl.find("SharedConstants + 608") != std::string::npos &&
        solo.hlsl.find("SelectToneCurve(") < solo.hlsl.find("void main("), "solo preamble and offset");
  const uint32_t composed = chain::FeatureBit(sp::kFeatureHdrScene) | chain::FeatureBit(sp::kFeatureToneCurve);
  const auto both = sp::InsertToneCurvePreamble(standin, curve, sp::ContextIn(sp::kFeatureToneCurve, composed));
  check(both.ok && both.hlsl.find("g_ToneCurve : packoffset(c39)") != std::string::npos &&
        both.hlsl.find("SharedConstants + 624") != std::string::npos, "composed preamble offset");
  check(!sp::InsertToneCurvePreamble(standin, "", sp::SoloContext(sp::kFeatureToneCurve)).ok,
        "missing selector refused");
  check(!sp::InsertToneCurvePreamble(standin, curve + curve, sp::SoloContext(sp::kFeatureToneCurve)).ok,
        "duplicate selector refused");
  check(!sp::InsertToneCurvePreamble(standin + standin, curve, sp::SoloContext(sp::kFeatureToneCurve)).ok,
        "duplicate declaration or entry point refused");
  check(!sp::InsertToneCurvePreamble(standin + "#ifndef __spirv__\n[shader(\"pixel\")]\n#endif\nvoid main() {}\n",
                                     curve, sp::SoloContext(sp::kFeatureToneCurve)).ok,
        "duplicate entry point refused");
  check(!sp::InsertToneCurvePreamble("void main() {}", curve, sp::SoloContext(sp::kFeatureToneCurve)).ok,
        "missing constant declarations refused");
  check(!sp::InsertToneCurvePreamble(solo.hlsl, curve, sp::SoloContext(sp::kFeatureToneCurve)).ok,
        "repeated insertion refused");
  // Synthetic program with the same structural anchors, independent of game files.
  std::vector<std::string> body(43, "\t// stand-in\n");
  body[0] = "\tr3.x = dot(r0.zxy, float3(1,0,0));\n";
  body[1] = "\tr3.y = dot(r0.zxy, float3(0,1,0));\n";
  body[9] = "\tr0.x = ps;\n";
  body[10] = "\tr1.x = r0.z * r0.x;\n";
  body[17] = "\tr3.z = r1.x * r0.z;\n";
  body[34] = "\tr0.x = dot(r1.xyz, float3(1,0,0));\n";
  body[35] = "\tr0.y = dot(r1.xyz, float3(0,1,0));\n";
  body[36] = "\tr0.z = dot(r1.xyz, float3(0,0,1));\n";
  body[37] = "\tr0.yzw = r0.xyz + r2.xyz;\n";
  std::string normal = standin.substr(0, standin.find("void main()")) + "void main() {\n";
  for (const auto& line : body) normal += line;
  normal += "}\n";
  const auto edit = sp::TransformNormalToneCurve(normal, curve, sp::SoloContext(sp::kFeatureToneCurve));
  check(edit.ok && edit.hlsl.find("float3 larecomp_tone_input = r0.xyz;") != std::string::npos &&
            edit.hlsl.find("SelectToneCurveForDraw(larecomp_tone_input, g_ToneCurve)") != std::string::npos,
        "normal curve stand-in inserts input and output");
  std::string with_hdr = normal;
  with_hdr.insert(with_hdr.find(body[34]), "\tr0.z = HdrToneLd(0, 0, 0);\n");
  check(sp::TransformNormalToneCurve(with_hdr, curve, sp::ContextIn(sp::kFeatureToneCurve, composed)).ok,
        "normal curve stand-in accepts the HDR stage");
  check(!sp::TransformNormalToneCurve(normal + body[17], curve, sp::SoloContext(sp::kFeatureToneCurve)).ok,
        "duplicate normal curve anchor refused");
  std::string damaged = normal;
  damaged.replace(damaged.find(body[37]), body[37].size(), "// missing output anchor\n");
  check(!sp::TransformNormalToneCurve(damaged, curve, sp::SoloContext(sp::kFeatureToneCurve)).ok,
        "missing normal curve output refused");
  constexpr uint32_t capture_feature = sp::kFeatureToneCapture;
  const uint32_t capture_bit = chain::FeatureBit(capture_feature);
  const auto before = chain::Permutations(composed, false);
  const auto after = chain::Permutations(composed | capture_bit, false);
  std::vector<uint32_t> words;
  for (uint32_t set : after.sets) words.push_back(chain::Word(set));
  check(before.sets.size() == 3 && before.dropped == 0 && after.sets.size() == 7 && after.dropped == 0 &&
            after.sets.size() <= chain::kMaxWordsPerShader && chain::kMaxStagesPerShader >= 3,
        "tone-map variants fit: three words before capture and seven after");
  check(chain::Pick(words, 0, 0) == 0 &&
            chain::Pick(words, chain::FeatureBit(sp::kFeatureToneCurve), 0) == chain::SoloWord(sp::kFeatureToneCurve) &&
            chain::Pick(words, composed, 0) == chain::Word(composed),
        "ordinary draws select their original words without the capture feature");
  const auto capture_def = sp::MakeToneCaptureVariant();
  check(capture_def.feature == capture_feature && capture_def.pixel_shaders.size() == 3 &&
            capture_def.vertex_shaders.size() == 2, "capture stage targets the three tone-map views");
  const sp::StageContext capture_solo{capture_feature, chain::FeatureBit(capture_feature), 608, 16};
  const sp::StageContext capture_with_curve{capture_feature,
      chain::FeatureBit(capture_feature) | chain::FeatureBit(sp::kFeatureToneCurve), 624, 16};
  std::string normal_capture = normal;
  normal_capture.insert(normal_capture.rfind('}'), "\toC0.xyz = result;\n");
  const auto game_capture = sp::TransformToneCapture(normal_capture, capture_solo, true, sp::ToneCurveView::kFog);
  check(game_capture.ok && game_capture.hlsl.find("float3 larecomp_curve_output = r0.xyz;") != std::string::npos &&
            game_capture.hlsl.find("r0.xyz = SelectToneCurveForDraw") == std::string::npos &&
            game_capture.hlsl.find("g_ToneCapture.x < 1.5f") > game_capture.hlsl.find("oC0.xyz = result;"),
        "capture-only normal variant retains the game curve and returns linear samples");
  const auto normal_selected = sp::TransformNormalToneCurve(normal_capture, curve, sp::SoloContext(sp::kFeatureToneCurve));
  const auto chosen_capture = sp::TransformToneCapture(normal_selected.hlsl, capture_with_curve, true, sp::ToneCurveView::kFog);
  check(normal_selected.ok && chosen_capture.ok &&
            chosen_capture.hlsl.find("r0.xyz = SelectToneCurveForDraw") < chosen_capture.hlsl.find("float3 larecomp_curve_output"),
        "normal capture composition samples the chosen curve before grading");
  const sp::StageContext capture_with_hdr{capture_feature,
      chain::FeatureBit(capture_feature) | chain::FeatureBit(sp::kFeatureHdrScene), 624, 16};
  const sp::StageContext capture_with_both{capture_feature,
      chain::FeatureBit(capture_feature) | composed, 640, 16};
  std::string normal_hdr_capture = with_hdr;
  normal_hdr_capture.insert(normal_hdr_capture.rfind('}'), "\toC0.xyz = HdrFinish(result);\n");
  const auto normal_game_hdr = sp::TransformToneCapture(normal_hdr_capture, capture_with_hdr, true, sp::ToneCurveView::kFog);
  const auto normal_hdr_selected = sp::TransformNormalToneCurve(normal_hdr_capture, curve,
      sp::ContextIn(sp::kFeatureToneCurve, composed));
  const auto normal_selected_hdr = sp::TransformToneCapture(normal_hdr_selected.hlsl, capture_with_both, true, sp::ToneCurveView::kFog);
  const auto capture_after_finish = [](const sp::VariantTransformResult& value) {
    const size_t finish = value.hlsl.find("oC0.xyz = HdrFinish(");
    const size_t sample = value.hlsl.find("oC0.xyz = g_ToneCapture.x");
    return value.ok && finish != std::string::npos && sample != std::string::npos && finish < sample;
  };
  check(capture_after_finish(normal_game_hdr) && normal_hdr_selected.ok && capture_after_finish(normal_selected_hdr) &&
            normal_selected_hdr.hlsl.find("g_ToneCapture : packoffset(c40)") != std::string::npos,
        "normal HDR capture composes with both the game and selected curves");
  check(!sp::TransformToneCapture(normal_capture + "oC0.xyz = another;", capture_solo, true, sp::ToneCurveView::kFog).ok &&
            !sp::TransformToneCapture(game_capture.hlsl, capture_solo, true, sp::ToneCurveView::kFog).ok,
        "capture transform refuses duplicate outputs and repeated edits");
  const auto view_standin = [&](sp::ToneCurveView view) {
    const bool fog = view == sp::ToneCurveView::kFog;
    constexpr size_t w = 20;
    std::vector<std::string> body(100, "\t// synthetic instruction\n");
    body[w] = "\tfloat white = rcp(White.x);\n";
    if (fog) {
      body[w - 10] = "\tr2.x = dot(r0.zxy, vectorA);\n";
      body[w - 9] = "\tr2.y = dot(r0.zxy, vectorB);\n";
      body[w - 2] = "\tr0.y = ps + 0;\n";
      body[w - 1] = "\tr1.y = r0.z + r0.y;\n";
      body[w + 6] = "\tr2.z = r1.y * value;\n";
      body[w + 7] = "\tps = rcp(value);\n";
      body[w + 9] = "\tr0.xyw = r2.zxy * value;\n";
    } else {
      body[w - 1] = "\tr1.xyz = other;\n";
      body[w + 2] = "\tr0.x = dot(r1.zxy, vectorA);\n";
      body[w + 4] = "\tr0.z = ps + 0;\n";
      body[w + 5] = "\tr0.y = dot(r1.xyz, vectorB);\n";
      body[w + 9] = "\tr1.w = r0.z + 0;\n";
      body[w + 21] = "\tr3.z = r1.w * value;\n";
      body[w + 22] = "\tps = rcp(value);\n";
      body[w + 24] = "\tr1.x = r3.z * r1.y;\n";
    }
    const size_t o = w + (fog ? 23 : 33);
    body[o] = "\tr0.y = dot(a, b);\n";
    body[o + 1] = "\tr0.z = dot(a, b);\n";
    body[o + 2] = "\tr0.w = dot(a, b);\n";
    body[o + 3] = "\tr0.x = dot(a, b);\n";
    body[w + 65] = "\toC0.xyz = result;\n";
    std::string text = standin.substr(0, standin.find("void main()")) + "void main() {\n";
    for (const auto& line : body) text += line;
    return text + "}\n";
  };
  for (const auto view : {sp::ToneCurveView::kFog, sp::ToneCurveView::kPolice}) {
    const std::string input = view_standin(view);
    const auto transformed = sp::TransformViewToneCurve(input, curve, sp::SoloContext(sp::kFeatureToneCurve), view);
    const auto capture_game_view = sp::TransformToneCapture(input, capture_solo, false, view);
    const auto capture_chosen_view = sp::TransformToneCapture(transformed.hlsl, capture_with_curve, false, view);
    check(capture_game_view.ok && capture_chosen_view.ok &&
              capture_game_view.hlsl.find("r0.yzw = SelectToneCurveForDraw") == std::string::npos &&
              capture_chosen_view.hlsl.find("r0.yzw = SelectToneCurveForDraw") <
                  capture_chosen_view.hlsl.find("float3 larecomp_curve_output"),
          "both view capture variants retain the game or selected curve");
    check(transformed.ok && transformed.hlsl.find("SelectToneCurveForDraw(larecomp_tone_input, g_ToneCurve)") != std::string::npos,
          "view stand-in inserts the curve output");
    if (transformed.ok) {
      const bool fog = view == sp::ToneCurveView::kFog;
      const auto position = [&](std::string_view text) { return transformed.hlsl.find(text); };
      const size_t saved = position(fog ? "float3 larecomp_tone_input = r0.xyz;" : "float3 larecomp_tone_input = r1.xyz;");
      const size_t scale = position(fog ? "larecomp_tone_input *= r0.y;" : "larecomp_tone_input *= r0.z;");
      const size_t start = position(fog ? "r2.x = dot" : "r0.x = dot(r1.zxy");
      const size_t exposure = position(fog ? "r0.y = ps + 0;" : "r0.z = ps + 0;");
      const size_t last_component = position("r0.w = dot(a, b);");
      const size_t mapped = position("r0.yzw = SelectToneCurveForDraw");
      const size_t grade = position("r0.x = dot(a, b);");
      check(saved < start && exposure < scale && saved < scale && last_component < mapped && mapped < grade,
            "view edit captures adapted input and maps before grading");
    }
    std::string shifted = input;
    shifted.insert(shifted.find("r0.y = dot(a, b)"), "// earlier HDR edit\n");
    check(sp::TransformViewToneCurve(shifted, curve, sp::ContextIn(sp::kFeatureToneCurve, composed), view).ok,
          "view stand-in accepts an earlier HDR edit");
    std::string bad = input;
    bad.replace(bad.find("r0.w = dot(a, b)"), 15, "missing");
    check(!sp::TransformViewToneCurve(bad, curve, sp::SoloContext(sp::kFeatureToneCurve), view).ok,
          "view stand-in refuses a missing output anchor");
    check(!sp::TransformViewToneCurve(input + "rcp(White.x)", curve, sp::SoloContext(sp::kFeatureToneCurve), view).ok,
          "view stand-in refuses repeated white");
    const std::string hdr = "float HdrToneLd(float a, float b, float4 c) { return a; }\n"
                            "float3 HdrFinish(float3 c) { return c; }\n";
    const auto hdr_edit = sp::TransformViewHdr(input, hdr, sp::SoloContext(sp::kFeatureHdrScene), view);
    check(hdr_edit.ok && hdr_edit.hlsl.find("HdrFinish(oC0.xyz)") != std::string::npos,
          "view HDR stand-in inserts the shoulder and output guard");
    if (hdr_edit.ok) {
      const auto capture_hdr_view = sp::TransformToneCapture(hdr_edit.hlsl, capture_solo, false, view);
      check(capture_hdr_view.ok && capture_hdr_view.hlsl.find("g_ToneCapture.x < 1.5f") >
                    capture_hdr_view.hlsl.find("HdrFinish(oC0.xyz)"),
            "view HDR capture returns its linear samples after the encode guard");
      const auto shoulder = hdr_edit.hlsl.find(view == sp::ToneCurveView::kFog
          ? "HdrToneLd(r1.y, White.x, g_HdrScene)" : "HdrToneLd(r1.w, White.x, g_HdrScene)");
      check(shoulder != std::string::npos && shoulder < hdr_edit.hlsl.find("HdrFinish(oC0.xyz)"),
            "view HDR shoulder uses its own luminance before the output guard");
      check(sp::TransformViewToneCurve(hdr_edit.hlsl, curve, sp::ContextIn(sp::kFeatureToneCurve, composed), view).ok,
            "view HDR and tone-curve transforms compose");
      const auto hdr_selected = sp::TransformViewToneCurve(hdr_edit.hlsl, curve,
          sp::ContextIn(sp::kFeatureToneCurve, composed), view);
      const auto hdr_capture_selected = sp::TransformToneCapture(hdr_selected.hlsl, capture_with_both, false, view);
      check(hdr_selected.ok && capture_after_finish(hdr_capture_selected) &&
                hdr_capture_selected.hlsl.find("g_ToneCapture : packoffset(c40)") != std::string::npos,
            "view HDR capture composes with the selected curve");
    }
    check(!sp::TransformViewHdr(input + "oC0.xyz = another;", hdr, sp::SoloContext(sp::kFeatureHdrScene), view).ok,
          "view HDR stand-in refuses a repeated output");
  }
  sp::VariantDef original_hdr;
  original_hdr.version = 7;
  original_hdr.input_xxh3 = 42;
  original_hdr.pixel_shaders.push_back({"normal", 123});
  original_hdr.transform = [](const sp::VariantShader&, std::string_view, const sp::StageContext&) {
    sp::VariantTransformResult result;
    result.ok = true;
    result.hlsl = "unchanged normal";
    return result;
  };
  sp::AddHdrSceneViews(&original_hdr, "shoulder");
  check(original_hdr.version == 7 && original_hdr.input_xxh3 == 42 && original_hdr.pixel_shaders.size() == 3 &&
            original_hdr.transform(original_hdr.pixel_shaders[0], "input", sp::SoloContext(sp::kFeatureHdrScene)).hlsl == "unchanged normal",
        "adding special views preserves the normal HDR transform and stamp");
  const std::string white = "#define White vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 16, 0x10)\n"
                            "float4 White : packoffset(c1);\n";
  const std::string gamma = "#define Gamma vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 32, 0x10)\n"
                            "float4 Gamma : packoffset(c2);\n";
  const std::string brightness = "#define BrightPassValues vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 48, 0x10)\n"
                                 "float4 BrightPassValues : packoffset(c3);\n";
  sp::ToneParameterRegisters regs{};
  check(sp::ToneParameterRegistersFromHlsl(white + gamma + brightness, &regs) && regs.white == 1 && regs.gamma == 2 && regs.brightness == 3,
        "both backends agree on synthetic parameter registers");
  regs = {7, 8};
  check(!sp::ToneParameterRegistersFromHlsl(white, &regs) && regs.white == 7 && regs.gamma == 8,
        "missing parameter leaves output unchanged");
  check(!sp::ToneParameterRegistersFromHlsl(white + gamma, &regs), "missing brightness refused");
  check(!sp::ToneParameterRegistersFromHlsl(white + white + gamma + brightness, &regs), "duplicate parameter refused");
  std::string bad = white + gamma + brightness;
  bad.replace(bad.find("packoffset(c1)"), 14, "packoffset(c2)");
  check(!sp::ToneParameterRegistersFromHlsl(bad, &regs), "backend binding mismatch refused");
  bad = white + gamma + brightness;
  bad.replace(bad.find(" + 16,"), 6, " + 17,");
  check(!sp::ToneParameterRegistersFromHlsl(bad, &regs), "unaligned offset refused");
  bad = white + gamma + brightness;
  bad.replace(bad.find(" + 16,"), 6, " + 4096,");
  check(!sp::ToneParameterRegistersFromHlsl(bad, &regs), "out-of-bank offset refused");
  bad = white + gamma + brightness;
  bad.insert(bad.find("0x10)") + 5, " * 2");
  check(!sp::ToneParameterRegistersFromHlsl(bad, &regs), "modified load refused");
  check(!sp::ToneParameterRegistersFromHlsl(white + gamma, nullptr), "null output refused");
  if (argc > 1) {
    const std::filesystem::path folder(argv[1]);
    const auto read = [&](const char* name) {
      std::ifstream file(folder / name, std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    };
    check(FlattenToneCurveSources(read("tone_curve_select.hlsli"), read("tone_curve_gt7.hlsli"),
                                  read("tone_curve_aces.hlsli"), read("tone_curve_agx.hlsli"), &output, &error),
          "actual shader sources");
    if (argc > 2) {
      const std::filesystem::path shaders(argv[2]);
      for (const char* name : {"xrage_postfx__PSToneMap.hlsl", "xrage_postfx__PSToneMapFogDistort.hlsl",
                               "xrage_postfx__PSToneMapFogPoliceCam.hlsl"}) {
        std::ifstream file(shaders / name, std::ios::binary);
        const std::string input{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        check(!input.empty() && sp::InsertToneCurvePreamble(input, output, sp::SoloContext(sp::kFeatureToneCurve)).ok,
              "translated shader preamble");
        check(sp::ToneParameterRegistersFromHlsl(input, &regs), "translated shader parameter bindings");
        if (std::string_view(name) == "xrage_postfx__PSToneMap.hlsl") {
          check(sp::TransformNormalToneCurve(input, output, sp::SoloContext(sp::kFeatureToneCurve)).ok,
                "normal translated shader curve anchors");
        } else {
          const auto view = std::string_view(name) == "xrage_postfx__PSToneMapFogDistort.hlsl"
                                ? sp::ToneCurveView::kFog : sp::ToneCurveView::kPolice;
          check(sp::TransformViewToneCurve(input, output, sp::SoloContext(sp::kFeatureToneCurve), view).ok,
                "translated view shader curve anchors");
          const auto hdr_edit = sp::TransformViewHdr(input, read("hdr_tonemap_shoulder.hlsli"),
                                                       sp::SoloContext(sp::kFeatureHdrScene), view);
          check(hdr_edit.ok, "translated view HDR anchors");
          if (hdr_edit.ok)
            check(sp::TransformViewToneCurve(hdr_edit.hlsl, output, sp::ContextIn(sp::kFeatureToneCurve, composed), view).ok,
                  "translated view HDR and tone curve compose");
        }
      }
    }
  }
  std::printf("Tone sources: %u checks, %u failed\n", checks, failed);
  return failed ? 1 : 0;
}

// The reflection height marker (reflect_marker.h): the rule, and the edit of a vertex shader's text. With folders of translated HLSL as
// arguments, every shader of the variant is edited from the real text; a second argument writes the edited files for a compiler to check.

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "shaderpack/pack_format.h"
#include "shaderpack/variant_chain.h"
#include "shaderpack/variants/reflect_marker.h"
#include "shaderpack/variants/text_edit.h"

namespace sp = larecomp::shaderpack;
namespace chain = larecomp::shaderpack::chain;

namespace {

int failures = 0;

void Check(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

// The height the game's shader flips a vertex about when the water is below every level of its colour: red whole metres, green the
// fraction, sea level 29 m down.
float BaseHeight(uint32_t colour) { return float((colour >> 16) & 0xFF) + float((colour >> 8) & 0xFF) / 255.0f - 29.0f; }
float Mirrored(float y, float height) { return height - std::fmax(y - height, 0.0f); }

void TestRule() {
  // The beach's marked vertex: the game's flip puts it far above everything.
  Check(Mirrored(-17.0f, BaseHeight(0x00FF0000)) == 226.0f, "a red of 255 is flipped to 226 m");
  Check(sp::HasNoReflectHeight(0x00FF0000), "a red of 255 has no height");
  Check(sp::HasNoReflectHeight(0x50FF0000) && sp::HasNoReflectHeight(0xFFFFFFFF), "whatever the other channels hold");
  bool only_full = true;
  for (uint32_t red = 0; red < 255; ++red) {
    only_full = only_full && !sp::HasNoReflectHeight(0xFF00FFFFu | (red << 16));
    // What the vertex shader reads: the channel as a fraction of 255.
    only_full = only_full && !(float(red) / 255.0f * 255.0f > sp::kReflectMarkerRedAbove);
  }
  Check(only_full, "every other red is a height and is kept");
  Check(255.0f / 255.0f * 255.0f > sp::kReflectMarkerRedAbove, "the shader's test takes 255");
}

std::string Fixture() {
  return "//     oPos.xyz = oPos.xyz * g_PosScale.xyz + g_PosOffset.xyz * oPos.w;\n"
         "void main(\n"
         "\t[[vk::location(3)]] in float4 iColor0 : COLOR0,\n"
         "\tout precise float4 oPos : SV_Position)\n"
         "{\n"
         "\tfloat4 c255 = asfloat(uint4(0x437F0000, 0x42000000, 0x3F800000, 0x0));\n"
         "\toPos.xyz = oPos.xyz * g_PosScale.xyz + g_PosOffset.xyz * oPos.w;\n"
         "\treturn;\n"
         "}\n";
}

void TestEdit() {
  const sp::VariantShader& shader = sp::kReflectMarkerShaders[0];
  const auto edited = sp::TransformReflectMarkerHlsl(shader, Fixture());
  Check(edited.ok, "the fixture is edited: " + edited.error);
  const size_t scale = edited.hlsl.find("g_PosScale", edited.hlsl.find("void main("));
  const size_t test = edited.hlsl.find("if (iColor0.x * 255.0 > 254.5)");
  const size_t end = edited.hlsl.find("return;");
  Check(test != std::string::npos && scale < test && test < end, "the test comes after the last write of the position");
  Check(!sp::TransformReflectMarkerHlsl(shader, edited.hlsl + Fixture()).ok, "two mains are refused");
  Check(edited.hlsl.find("//     oPos.xyz") != std::string::npos && edited.hlsl.find("oPos.w;\n\tif") > edited.hlsl.find("void main("), "the comment that quotes the line is left alone");

  std::string no_rule = Fixture();
  no_rule.replace(no_rule.find("0x437F0000"), 10, "0x3F800000");
  Check(!sp::TransformReflectMarkerHlsl(shader, no_rule).ok, "a shader without the height rule is refused");
  std::string no_position = Fixture();
  no_position.replace(no_position.rfind("g_PosScale"), 10, "g_Other000");
  Check(!sp::TransformReflectMarkerHlsl(shader, no_position).ok, "a shader without the position write is refused");

  const sp::VariantDef def = sp::MakeReflectMarkerVariant();
  const chain::FeatureInfo* row = chain::Find(sp::kFeatureReflectMarker);
  Check(row && row->name == def.name && row->stage == chain::Stage::kVertex && row->spec_twin && row->constants_bytes == 0 && def.vertex &&
            def.needs_rpf && def.pixel_shaders.size() == 5,
        "the variant matches its row");
}

void TestRetail(const std::filesystem::path& root, const std::filesystem::path& out) {
  for (const sp::VariantShader& shader : sp::kReflectMarkerShaders) {
    std::filesystem::path file;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
      if (entry.path().stem().string() == shader.name && entry.path().extension() == ".hlsl") file = entry.path();
    }
    Check(!file.empty(), std::string("found ") + std::string(shader.name));
    if (file.empty()) continue;
    std::ifstream in(file, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto edited = sp::TransformReflectMarkerHlsl(shader, text);
    Check(edited.ok, edited.error);
    if (edited.ok && !out.empty()) {
      std::ofstream(out / file.filename(), std::ios::binary) << edited.hlsl;
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  TestRule();
  TestEdit();
  if (argc > 1) TestRetail(argv[1], argc > 2 ? argv[2] : "");
  std::printf(failures ? "%d checks failed\n" : "reflect marker: all checks passed\n", failures);
  return failures != 0;
}

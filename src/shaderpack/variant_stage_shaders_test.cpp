#include "shaderpack/variant_stage_shaders.h"
#include "os/file_replace.h"
#include "shaderpack/xex_image.h"
#include "shaderpack/variant_pack_format.h"

#include <algorithm>
#include <iostream>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>

namespace sp = larecomp::shaderpack;
namespace fs = std::filesystem;

class Sink final : public sp::ProgressSink {
 public:
  void BeginPhase(const std::string&, int) override {}
  void Step(const std::string& name) override { steps.push_back(name); }
  void Log(sp::LogLevel level, const std::string& text) override {
    if (level == sp::LogLevel::kWarn) warnings.push_back(text);
  }
  bool Cancelled() const override { return cancel_after_step && !steps.empty(); }
  std::vector<std::string> steps;
  std::vector<std::string> warnings;
  bool cancel_after_step = false;
};

bool CheckToneRegisters(uint64_t key, uint32_t feature) {
  sp::ShaderSource source{.key = key, .name = "synthetic"};
  sp::VariantDef def{.feature = feature, .name = "synthetic"};
  def.transform = [](const auto&, std::string_view text, const auto&) {
    return sp::VariantTransformResult{.ok = true, .hlsl = std::string(text)};
  };
  const std::string declarations =
      "#define White vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 16, 0x10)\n"
      "float4 White : packoffset(c1);\n"
      "#define Gamma vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 32, 0x10)\n"
      "float4 Gamma : packoffset(c2);\n"
      "#define BrightPassValues vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 48, 0x10)\n"
      "float4 BrightPassValues : packoffset(c3);\n";
  std::string input = declarations;
  const sp::StageHooks hooks{
      .translate = [&](const auto&, auto* out, auto*) {
        out->stage = sp::ShaderStage::kPixel;
        out->hlsl = input;
        return true;
      },
      .warn = [](const auto&) {}};
  const std::vector<sp::Target> targets{{{"synthetic", key}, &source}};
  const auto run = [&](bool valid) {
    sp::StagePlan plan{&def};
    std::vector<sp::StageCompile> jobs;
    std::string error;
    if (!sp::PlanStageShaders(def, *sp::chain::Find(def.feature), targets, hooks, &plan, &jobs, &error)) return false;
    for (auto& job : jobs) job.verdict = sp::CompileVerdict::kOk;
    Sink sink;
    sp::StageShaders made;
    if (!sp::BuildStageShaders(plan, jobs, sink, [](size_t) { return true; }, hooks, &made, &error)) return false;
    if (!valid) return made.made.empty() && jobs.empty();
    return made.made.size() == 1 && made.made[0].tone_registers == sp::variant_pack_detail::ToneRegisters(1, 2, 3);
  };
  const bool valid = run(true);
  input = declarations.substr(0, declarations.find("#define Gamma"));
  const bool missing = run(false);
  input = declarations;
  input.replace(input.find("packoffset(c2)"), 14, "packoffset(c3)");
  const bool mismatch = run(false);
  if (!valid || !missing || !mismatch) std::cerr << "Tone register metadata was lost or accepted invalid bindings\n";
  std::cout << "Tone register metadata for " << key << ": 3 checks, " << unsigned(!valid) + unsigned(!missing) + unsigned(!mismatch)
            << " failed\n";
  return valid && missing && mismatch;
}

bool CheckComposedToneRegisters() {
  const fs::path dir = larecomp::os::UniqueTempPath(fs::temp_directory_path() / "tone-register-pack-test");
  fs::create_directory(dir);
  sp::ContainerSet shaders;
  shaders.shaders = {{.key = 42, .name = "synthetic"}};
  std::vector<sp::VariantDef> defs;
  for (const auto feature : {sp::kFeatureHdrScene, sp::kFeatureToneCurve}) {
    auto& def = defs.emplace_back();
    def.feature = feature;
    def.name = sp::chain::Find(feature)->name;
    def.pixel_shaders = {{"synthetic", 42}};
    def.transform = [feature](const auto&, std::string_view text, const auto&) {
      return sp::VariantTransformResult{.ok = true, .hlsl = std::string(text) + std::to_string(feature)};
    };
  }
  const auto translate = [](const auto&, auto* out, auto*) {
    out->stage = sp::ShaderStage::kPixel;
    out->hlsl =
        "#define White vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 16, 0x10)\n"
        "float4 White : packoffset(c1);\n"
        "#define Gamma vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 32, 0x10)\n"
        "float4 Gamma : packoffset(c2);\n"
        "#define BrightPassValues vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 48, 0x10)\n"
        "float4 BrightPassValues : packoffset(c3);\n";
    return true;
  };
  const auto start = [](sp::DxcStatus*) -> sp::StageCompiler {
    return [](sp::StageCompile& job, const auto&) {
      job.blobs.spirv = {3, 2, 35, 7};
      return sp::CompileVerdict::kOk;
    };
  };
  auto step = sp::variant_pack_detail::CreateVariantStep(std::move(defs), translate, start);
  Sink sink;
  const auto result = step->Build({.containers = &shaders, .out_dir = dir, .formats = sp::kSpirv, .threads = 1, .sink = &sink});
  std::ifstream file(dir / sp::kVariantPackFileName, std::ios::binary);
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  file.close();
  sp::ParsedVariantPack pack;
  std::string error;
  bool ok = result.built && sp::ParseVariantPack(bytes, {.formats_needed = sp::kSpirv}, &pack, &error);
  unsigned checked = 0;
  for (const auto& entry : pack.entries) {
    if (!sp::chain::HasFeature(entry.variant, sp::kFeatureToneCurve)) continue;
    ++checked;
    ok &= entry.tone_registers == sp::variant_pack_detail::ToneRegisters(1, 2, 3);
  }
  ok &= checked == 2;  // The tone-only and HDR-plus-tone entries both carry the bindings.
  fs::remove_all(dir);
  if (!ok) std::cerr << "Composed tone register metadata was lost: " << result.message << ' ' << error << '\n';
  std::cout << "Composed tone register metadata: " << checked << " entries checked\n";
  return ok;
}

bool CheckOrder(bool reverse) {
  const sp::VariantDef first{.feature = sp::kFeatureGBuffer, .name = "first"};
  const sp::VariantDef middle{.feature = sp::kFeatureHeadlight, .name = "middle"};
  const sp::VariantDef last{.feature = sp::kFeatureGBuffer, .name = "last"};
  std::array<sp::ShaderSource, 6> sources;
  std::vector<sp::StageCompile> jobs(sources.size());
  std::vector<sp::StagePlan> plans{{&first}, {&middle}, {&last}};
  for (size_t i = 0; i < sources.size(); ++i) {
    auto& source = sources[i];
    source.key = i + 1;
    source.name = std::to_string(source.key);
    auto& plan = plans[i < 3 ? 0 : i < 5 ? 1 : 2];
    jobs[i].first_target = plan.targets.size();
    plan.targets.push_back({{{source.name, source.key}, &source}, {.ok = true}, 0, i});
  }
  // Publish every outcome in reverse order before the waiting caller resumes.
  size_t pending = jobs.size();
  const auto complete = [&](size_t i) {
    jobs[i].error = sources[i].name;
    jobs[i].verdict = i == 1 ? sp::CompileVerdict::kFailed :
                      i == 3 || i == 4 ? sp::CompileVerdict::kStop : sp::CompileVerdict::kOk;
  };
  const auto wait = [&](size_t index) {
    if (reverse) {
      while (pending != 0) complete(--pending);
    } else {
      complete(index);
    }
    return true;
  };
  Sink sink;
  std::vector<std::string> stages, warnings;
  std::vector<uint64_t> entries, solos;
  const sp::StageHooks hooks{.warn = [&](const auto& line) { warnings.push_back(line); }};
  sp::MergeVariantStages(plans, jobs, sink, wait, hooks,
                        [&](const auto& plan, bool ok, const auto& made, const auto& error) {
    stages.push_back(ok ? plan.def->name : error);
    if (ok) {
      for (const auto& entry : made.made) entries.push_back(entry.key);
      for (const auto& solo : made.solo) solos.push_back(solo.key);
    }
    return true;
  });
  if (stages == std::vector<std::string>{"first", "4", "last"} && entries == std::vector<uint64_t>{1, 3, 6} &&
      solos == entries && sink.steps == std::vector<std::string>{"1", "2", "3", "6"} && warnings.size() == 1 &&
      warnings.front().find("did not compile: 2") != std::string::npos) return true;
  std::cerr << "Expected variant and target order, including the first stop and the failed target's warning\n";
  return false;
}

// The optional pack fixture exercises the main builder's real on-disk stamp
// after the same injected outcomes. The synthetic shaders still go through the
// normal variant planning, compile and pack-writing paths.
struct SyntheticStep final : sp::VariantStep {
  sp::VariantStep& step;
  const sp::ContainerSet& shaders;
  sp::VariantStepResult result;
  SyntheticStep(sp::VariantStep& step, const sp::ContainerSet& shaders) : step(step), shaders(shaders) {}
  bool NeedsRpfShaders() const override { return false; }
  std::vector<sp::StampLine> ExpectedStampLines() const override { return step.ExpectedStampLines(); }
  sp::VariantStepResult Build(const sp::VariantStepInput& input) override {
    auto test_input = input;
    test_input.containers = &shaders;
    return result = step.Build(test_input);
  }
};

enum class Fault { kException, kRejected, kCancel, kExtraStart, kNoCompiles };

bool CheckBuild(unsigned threads, bool composition, Fault fault, const sp::BuildRequest* fixture, const fs::path& seed) {
  Sink sink;
  sink.cancel_after_step = fault == Fault::kCancel;
  const fs::path dir = larecomp::os::UniqueTempPath(fs::temp_directory_path() / "shader-variant-test");
  fs::create_directory(dir);
  sp::ContainerSet shaders;
  shaders.shaders = {{.key = 1, .name = "first"}, {.key = 2, .name = "second"}};
  std::vector<sp::VariantDef> defs;
  for (auto feature : {sp::kFeatureGBuffer, sp::kFeatureHeadlight}) {
    auto& def = defs.emplace_back();
    def.name = sp::chain::Find(feature)->name;
    def.feature = feature;
    def.version = 999;
    def.pixel_shaders = {{"first", 1}, {"second", 2}};
    def.transform = [fault, feature](const auto&, std::string_view text, const auto&) {
      if (fault == Fault::kNoCompiles) return sp::VariantTransformResult{.skip = true};
      return sp::VariantTransformResult{.ok = true, .hlsl = std::string(text) + std::to_string(feature)};
    };
    if (!composition) break;
  }
  const auto caller = std::this_thread::get_id();
  std::atomic<unsigned> compiles{0};
  std::atomic<bool> ran_on_expected_thread{false};
  unsigned starts = 0;
  const auto make_compiler = [&](sp::DxcStatus* status) -> sp::StageCompiler {
    if (++starts > 1 && fault == Fault::kExtraStart) {
      status->message = "fake start failure";
      return {};
    }
    return [&](sp::StageCompile& job, const auto&) {
      ++compiles;
      if (job.label.starts_with("first [") && (job.label.contains("features") == composition)) {
        ran_on_expected_thread = (std::this_thread::get_id() == caller) == (threads == 1);
        if (fault == Fault::kException) {
          if (threads == 1) throw std::runtime_error("fake compile exception");
          throw 1;  // A non-standard exception must also reach the step.
        }
        if (fault == Fault::kRejected) {
          job.error = "error: bad HLSL";
          return sp::CompileVerdict::kFailed;
        }
      }
      job.blobs.spirv = {3, 2, 35, 7};
      return sp::CompileVerdict::kOk;
    };
  };
  auto step = sp::variant_pack_detail::CreateVariantStep(std::move(defs),
      [](const auto& source, auto* out, auto*) {
        out->stage = sp::ShaderStage::kPixel;
        out->hlsl = source.name;
        return true;
      }, make_compiler);
  sp::VariantStepResult result;
  bool disk_ok = true;
  const bool should_build = fault != Fault::kException && fault != Fault::kCancel;
  if (fixture) {
    for (const char* file : {sp::kPackFileName, sp::kStampFileName}) fs::copy_file(seed / file, dir / file);
    SyntheticStep synthetic(*step, shaders);
    auto request = *fixture;
    request.out_dir = dir;
    request.sink = &sink;
    request.variant_step = &synthetic;
    request.threads = threads;
    const auto build = sp::BuildShaderPacks(request);
    result = std::move(synthetic.result);
    sp::Stamp stamp;
    std::string error;
    disk_ok = build.ok() && build.variants_only && sp::Stamp::Read(dir / sp::kStampFileName, &stamp, &error);
    disk_ok &= std::any_of(stamp.lines().begin(), stamp.lines().end(), [](const auto& line) {
      return line.key.starts_with(sp::kStampVariantsPrefix);
    }) == should_build;
    const auto current = sp::CheckStamp(dir, fixture->formats, {fixture->game_root, fixture->dxc_dir}, &synthetic);
    disk_ok &= current.main_ok && current.variants_ok == should_build;
  } else {
    auto previous_log = sp::SetLogCallback([&](auto level, const auto& text) { sink.Log(level, text); });
    result = step->Build({.containers = &shaders, .out_dir = dir, .formats = sp::kSpirv, .threads = threads, .sink = &sink});
    sp::SetLogCallback(std::move(previous_log));
    if (should_build && result.built) {
      sp::Stamp stamp;
      for (const auto& line : result.stamp_lines) stamp.Set(line.key, line.value);
      stamp.Set(sp::kStampVariantsFormats, uint64_t(sp::kSpirv));
      stamp.SetHex(sp::kStampVariantsMainPackXxh3, 123);
      stamp.SetHex("pack_xxh3", 123);
      stamp.Set(sp::kStampVariantsPackSize, uint64_t(fs::file_size(dir / sp::kVariantPackFileName)));
      std::string error;
      disk_ok = sp::CheckVariantStamp(stamp, *step, dir, sp::kSpirv, &error);
      if (!disk_ok) std::cerr << "The built variant stamp is stale: " << error << '\n';
    }
  }
  const bool has_pack = fs::exists(dir / sp::kVariantPackFileName);
  fs::remove_all(dir);
  bool ok = disk_ok && result.built == should_build && has_pack == should_build && (result.stamp_lines.empty() == !should_build);
  if (fault == Fault::kException) {
    ok &= ran_on_expected_thread && result.message.contains(threads == 1 ? "fake compile exception" : "unknown exception");
  }
  if (fault == Fault::kRejected) {
    const auto key = composition ? "variants_composed_left_out" : "variants_gbuffer_failed_shaders";
    ok &= ran_on_expected_thread && std::any_of(result.stamp_lines.begin(), result.stamp_lines.end(), [&](const auto& line) {
      return line.key == key && line.value.contains("bad HLSL");
    });
  }
  if (fault == Fault::kCancel) ok &= sink.steps.size() == 1 && result.message.contains("cancelled");
  if (fault == Fault::kExtraStart) {
    ok &= starts == 2 && compiles == 2 && std::count_if(sink.warnings.begin(), sink.warnings.end(), [](const auto& line) {
      return line.contains("fake start failure");
    }) == 1;
  }
  if (fault == Fault::kNoCompiles) ok &= starts == 1 && compiles == 0;
  if (!ok) std::cerr << "Unexpected build result with " << threads << " threads, composition "
                     << composition << ", fault " << int(fault) << ": " << result.message << '\n';
  return ok;
}

uint64_t TestFnv(const uint8_t* bytes, size_t size) {
  uint64_t value = 1469598103934665603ull;
  for (size_t i = 0; i < size; ++i) value = (value ^ bytes[i]) * 1099511628211ull;
  return value;
}

bool CheckVariantStampFixture() {
  const fs::path dir = larecomp::os::UniqueTempPath(fs::temp_directory_path() / "variant-stamp-test");
  fs::create_directory(dir);
  sp::VariantDef def{.feature = sp::kFeatureShadowFilter, .name = "test", .version = 1};
  auto step = sp::CreateVariantStep({def});
  sp::Stamp stamp;
  for (const auto& line : step->ExpectedStampLines()) stamp.Set(line.key, line.value);
  stamp.Set(sp::kStampVariantsFormats, uint64_t(sp::kDxil));
  stamp.SetHex(sp::kStampVariantsMainPackXxh3, 123);
  stamp.SetHex("pack_xxh3", 123);
  stamp.Set("variants_test_left_out", "fixture");
  stamp.Set("variants_test_failed_shaders", "fixture");
  stamp.Set("variants_test_shaders", "fixture");
  stamp.Set("variants_test_vs_keys", "fixture");
  stamp.Set("variants_composed", "0");
  stamp.Set("variants_pack_xxh3", "fixture");
  sp::VariantPackNewEntry entry;
  entry.key = 1;
  entry.variant = sp::chain::SoloWord(sp::kFeatureShadowFilter);
  entry.dxil = {1, 2, 3};
  std::string error;
  uint32_t formats = sp::kDxil;
  const auto write_pack = [&](uint32_t word) {
    entry.variant = word;
    std::vector<uint8_t> bytes;
    if (!sp::LayOutVariantPack({&entry, 1}, formats, sp::kPackVersion, &TestFnv, &bytes, &error)) return false;
    std::ofstream output(dir / sp::kVariantPackFileName, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    output.close();
    stamp.Set(sp::kStampVariantsPackSize, uint64_t(bytes.size()));
    return bool(output);
  };
  bool ok = write_pack(entry.variant) && sp::CheckVariantStamp(stamp, *step, dir, sp::kDxil, &error);
  formats = sp::kDxil | sp::kSpirv;
  stamp.Set(sp::kStampVariantsFormats, uint64_t(formats));
  ok &= write_pack(entry.variant);
  ok &= !sp::CheckVariantStamp(stamp, *step, dir, formats, &error) && error.contains("lacks a blob");
  formats = sp::kDxil;
  stamp.Set(sp::kStampVariantsFormats, uint64_t(formats));
  ok &= write_pack(entry.variant);
  stamp.Set("variants_other_version", "1");
  ok &= !sp::CheckVariantStamp(stamp, *step, dir, sp::kDxil, &error) && error.contains("variants_other_version");
  stamp.RemovePrefix("variants_other_");
  ok &= write_pack(sp::chain::SoloWord(16));
  ok &= !sp::CheckVariantStamp(stamp, *step, dir, sp::kDxil, &error) && error.contains("feature 16");
  // Exercise the real entry point with tiny synthetic files, without game data or DXC.
  for (const char* name : {"default.xex", "xarchive_cache.rpf", sp::kPackFileName})
    std::ofstream(dir / name, std::ios::binary) << "fixture";
  sp::StampInputs inputs;
  inputs.formats = sp::kDxil;
  inputs.xex = sp::StatFile(dir / "default.xex");
  inputs.rpf = sp::StatFile(dir / "xarchive_cache.rpf");
  inputs.pack_size = sp::StatFile(dir / sp::kPackFileName).size;
  inputs.pack_xxh3 = 123;
  auto complete = sp::MakeMainStamp(inputs);
  for (const auto& line : stamp.lines()) complete.Set(line.key, line.value);
  ok &= complete.Write(dir / sp::kStampFileName, &error);
  const auto check = sp::CheckStamp(dir, sp::kDxil, {dir, {}}, step.get());
  ok &= check.main_ok && !check.variants_ok && check.why.contains("feature 16");
  fs::remove_all(dir);
  if (!ok) std::cerr << "Variant stamp fixture failed: " << error << '\n';
  return ok;
}

int main(int argc, char** argv) {
  bool ok = CheckToneRegisters(42, sp::kFeatureToneCurve);
  ok &= CheckToneRegisters(0x3CBEFE8CCD0B259Eull, sp::kFeatureHdrScene);
  ok &= CheckComposedToneRegisters() && CheckVariantStampFixture() && CheckOrder(true) && CheckOrder(false);
  sp::BuildRequest fixture;
  sp::XexImage image;
  if (argc == 4) {
    fixture.game_root = argv[1];
    fixture.dxc_dir = argv[2];
    fixture.formats = sp::kDxil | sp::kSpirv;
    std::string error;
    if (!sp::LoadXexImage(fixture.game_root / "default.xex", &image, &error)) {
      std::cerr << error << '\n';
      return 1;
    }
    image.data.resize(sp::kGuestImageSize, 0);
    fixture.image = {image.data.data(), image.data.size()};
  } else if (argc != 1) {
    std::cerr << "Pass game, compiler and seed pack folders for the on-disk stamp check\n";
    return 1;
  }
  for (bool composition : {false, true}) {
    for (unsigned threads : {1u, 2u}) {
      for (auto fault : {Fault::kException, Fault::kRejected}) {
        ok &= CheckBuild(threads, composition, fault, argc == 4 ? &fixture : nullptr, argc == 4 ? argv[3] : "");
      }
    }
  }
  if (argc == 1) {
    for (auto fault : {Fault::kCancel, Fault::kExtraStart, Fault::kNoCompiles}) {
      ok &= CheckBuild(2, false, fault, nullptr, {});
    }
  }
  return ok ? 0 : 1;
}

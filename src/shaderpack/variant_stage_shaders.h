#pragma once
// ===========================================================================
// LARecomp shader pack builder -- plan a stage's compiles and merge their results in target order.
// ===========================================================================
// The planner and merge take hooks for translation, compile results, progress and warnings, so they can be exercised without DXC or game files.
//
// What becomes of each shader is its own (variant_shader_fate.h):
// - If the stage edits do not apply to the shader text, skip that variant, warn and continue.
//   - its edited text does not compile (or breaks the blob contract the runtime relies on)
// - If DXC rejects it, skip that variant and include the compiler's first error line in the warning.
// The other variants can proceed. A shader with an alpha-test twin keeps both or neither. If the twin fails to compile,
//                                                    takes the variant 0 entry of the same shader with it, so the pack never has half a shader.
//   - the compile could not be tried or must not go on (a cancel; no usable compiler: dxil.dll or dxcompiler missing, an unsigned DXIL, a blob that is not DXIL / SPIR-V)
//                                                 -> the stage stops, as before: that is the build, not one shader. The step still succeeds without this stage (variant_pack.cpp).
// A stage with no shader made at all (every one left out or failed) is still a failure of the stage, with the first reason (the caller).
//
// A partial set is a SUCCESS with warnings, never a failure: the step returns `built`, the builder reports no error to the boot popup (the popup shows a phase and the shader being done;
// each failed shader still takes its progress step), the warnings go to the log and to logs/shader_build.txt, and the stamp names the shaders (variants_<stage>_failed_shaders). The renderer
// draws the game's own shader for a shader with no variant.
//
// Pure: no compiler, no I/O (the hooks do that).
// ===========================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "shaderpack/builder.h"
#include "shaderpack/hash.h"
#include "shaderpack/hlsl_source.h"
#include "shaderpack/variant_chain.h"
#include "shaderpack/variant_pack.h"
#include "shaderpack/variant_pack_format.h"
#include "shaderpack/variant_shader_fate.h"
#include "shaderpack/variants/tone_curve_registers.h"

namespace larecomp::shaderpack {

// A shader of a stage and where its container is.
struct Target {
  VariantShader shader;
  const ShaderSource* source = nullptr;
};

// What one stage made for one shader on its own: the composition pass builds from these.
struct SoloShader {
  uint32_t feature = 0;
  uint64_t key = 0;
  bool vertex = false;
  uint32_t spec_mask = 0;  // the shader's spec mask
  VariantShader shader;
  const ShaderSource* source = nullptr;
};

struct StageBlobs {
  std::vector<uint8_t> dxil;
  std::vector<uint8_t> spirv;
};

// How one compile of a text ended.
//   kOk      the blobs are in place (the formats asked, checked)
//   kFailed  THIS text does not compile, or its blobs break the contract the runtime relies on: the shader loses its variant
//   kStop    not this shader's doing: a cancel, or a compiler that cannot be used at all (not found, not able to sign, producing something that is not a DXIL / SPIR-V blob)
enum class CompileVerdict : uint8_t { kOk, kFailed, kStop };

struct StageHooks {
  // The translator's text of a shader's container (TranslateContainer).
  std::function<bool(const ShaderSource& source, TranslatedShader* out, std::string* error)> translate;
  // One line for the log, a warning.
  std::function<void(const std::string& line)> warn;
};

struct StageCompile {
  std::string hlsl;
  uint32_t spec;
  std::string label;
  ShaderStage stage;
  size_t first_target;
  StageBlobs blobs;
  std::string error;
  CompileVerdict verdict = CompileVerdict::kFailed;
  std::exception_ptr exception{};
};

using StageCompiler = std::function<CompileVerdict(StageCompile&, const std::function<bool()>&)>;
using StartStageCompiler = std::function<StageCompiler(DxcStatus*)>;

namespace variant_pack_detail {
// Compiler and translator substitutes for testing the full variant step.
std::unique_ptr<VariantStep> CreateVariantStep(std::vector<VariantDef> variants,
                                               decltype(StageHooks::translate) translate,
                                               StartStageCompiler start);
}

inline constexpr size_t kNoStageCompile = size_t(-1);

struct PlannedTarget {
  Target target;
  VariantTransformResult edit;
  uint32_t spec_mask;
  size_t zero = kNoStageCompile;
  size_t twin = kNoStageCompile;
  uint32_t tone_registers = 0;
};

struct StagePlan {
  const VariantDef* def;
  std::array<uint64_t, kVariantVertexShaders> vs_keys{};
  std::vector<PlannedTarget> targets;
  std::vector<std::string> warnings;
  std::string error;  // a terminal planning error, after the targets above
};

// The first line of a compiler's message that says what is wrong: the first one with "error:" in it (dxc: "<file>:<line>:<col>: error: ..."), else the first line that is not empty (the header
// line "dxc failed for <shader> (...):" when dxc gave no diagnostics). At most `max_chars` of it (an overlong line is cut and ends with "...").
inline std::string FirstErrorLine(std::string_view text, size_t max_chars = 240) {
  std::string_view first;
  std::string_view chosen;
  while (!text.empty()) {
    const size_t eol = text.find('\n');
    std::string_view line = text.substr(0, eol);
    text = eol == std::string_view::npos ? std::string_view() : text.substr(eol + 1);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    if (line.empty()) continue;
    if (first.empty()) first = line;
    if (line.find("error:") != std::string_view::npos) {
      chosen = line;
      break;
    }
  }
  if (chosen.empty()) chosen = first;
  std::string out(chosen);
  if (out.size() > max_chars) {
    out.resize(max_chars > 3 ? max_chars - 3 : max_chars);
    out += "...";
  }
  return out;
}

// What BuildStageShaders made.
struct StageShaders {
  std::vector<VariantPackNewEntry> made;  // entries of the shaders that were made (variant 0 and, with a twin, variant 1), in target order
  std::vector<SoloShader> solo;           // one per shader made, for the composition pass
  ShaderFateTally fates;                  // built, left out (by reason), failed (no variant for them: the edits did not fit, or the text did not compile)
  size_t compiles = 0;                    // distinct texts compiled for spec variant 0
  size_t twin_compiles = 0;               // distinct texts compiled for the spec variant 1 twin
};

inline bool PlanStageShaders(const VariantDef& def, const chain::FeatureInfo& row, const std::vector<Target>& targets,
                             const StageHooks& hooks, StagePlan* plan, std::vector<StageCompile>* jobs, std::string* error) {
  const ShaderStage stage = def.vertex ? ShaderStage::kVertex : ShaderStage::kPixel;
  const char* const stage_text = def.vertex ? "vertex" : "pixel";
  const StageContext context = SoloContext(def.feature);
  std::unordered_map<std::string, size_t> zero_jobs, twin_jobs;
  for (const Target& target : targets) {
    const ShaderSource* source = target.source;
    TranslatedShader translated;
    if (!hooks.translate(*source, &translated, error)) {
      *error = source->name + ": " + *error;
      return false;
    }
    if (translated.stage != stage) {
      *error = std::format("{} is not a {} shader", source->name, stage_text);
      return false;
    }
    const size_t target_index = plan->targets.size();
    auto& shader = plan->targets.emplace_back(PlannedTarget{target, def.transform(target.shader, translated.hlsl, context), translated.spec_mask});
    if (FateOf(shader.edit) != ShaderFate::kBuilt) continue;
    const bool special_hdr = def.feature == kFeatureHdrScene &&
        (target.shader.key == 0x3CBEFE8CCD0B259Eull || target.shader.key == 0x8CD1E132C87ED1ABull);
    if (def.feature == kFeatureToneCurve || special_hdr) {
      ToneParameterRegisters registers;
      if (!ToneParameterRegistersFromHlsl(translated.hlsl, &registers)) {
        shader.edit.ok = false;
        shader.edit.hlsl.clear();
        shader.edit.error = "tone parameter registers are missing or disagree between backends";
        continue;
      }
      shader.tone_registers = variant_pack_detail::ToneRegisters(uint8_t(registers.white), uint8_t(registers.gamma), uint8_t(registers.brightness));
    }
    const std::string hlsl = std::move(shader.edit.hlsl);
    // Assign the first target's label to each distinct text and spec, including when that compile fails.
    const auto add = [&](uint32_t spec, auto& seen, std::string key) {
      const auto [it, inserted] = seen.try_emplace(std::move(key), jobs->size());
      if (inserted) {
        const auto label = std::format("{} [{}] ({} variant{})", source->name, Hex64(source->key), def.name, spec ? ", spec variant 1" : "");
        jobs->push_back({hlsl, spec, label, stage, target_index, {}, {}});
      }
      return it->second;
    };
    shader.zero = add(0, zero_jobs, hlsl);
    if (row.spec_twin && translated.spec_mask != 0) {
      shader.twin = add(translated.spec_mask, twin_jobs, hlsl + std::format("\n//spec {}", translated.spec_mask));
    }
  }
  return true;
}

// Read only ready jobs, in target order. The caller supplies the wait, and every target
// processed before a fatal error takes one progress step.
inline bool BuildStageShaders(const StagePlan& plan, const std::vector<StageCompile>& jobs, ProgressSink& sink,
                              const auto& wait, const StageHooks& hooks, StageShaders* out, std::string* error) {
  const VariantDef& def = *plan.def;
  const auto& vs_keys = plan.vs_keys;
  StageShaders& made = *out;
  for (size_t i = 0; i < plan.targets.size(); ++i) {
    const PlannedTarget& shader = plan.targets[i];
    const Target& target = shader.target;
    const ShaderSource* source = target.source;
    const std::string key_hex = Hex64(source->key);
    const VariantTransformResult& variant = shader.edit;
    const ShaderFate fate = made.fates.Note(source->name, key_hex, variant);
    if (fate == ShaderFate::kLeftOut) {
      sink.Step(source->name);
      continue;
    }
    if (fate == ShaderFate::kFailed) {
      // If the edit cannot apply to this shader, it keeps the game's shader for this stage. Other variants still build (variant_shader_fate.h).
      hooks.warn(FailedShaderLine(def.name, source->name, key_hex, variant.error));
      sink.Step(source->name);
      continue;
    }
    if (sink.Cancelled() || !wait(shader.zero)) {
      *error = "The shader build was cancelled.";
      return false;
    }

    // The blobs: spec variant 0 (no alpha test, the formats of the main pack, the same dxc arguments as every other shader of the pack, dxc.h) and, for a stage with an alpha test twin
    // (the row's spec_twin) and a shader with a spec mask, the same text compiled with the shader's own mask, for the draws that have the alpha test or alpha to coverage on (a pixel shader), or
    // the packed normal (a vertex shader). A shader with no spec mask has no spec variant 1 in the main pack either, so it has no twin. Both are compiled before anything of the shader is kept:
    // a shader whose text does not compile in either has no variant at all (local light replay-DXC), never half of one.
    const StageCompile& base = jobs[shader.zero];
    const bool want_twin = base.verdict == CompileVerdict::kOk && shader.twin != kNoStageCompile;
    const StageBlobs* zero = &base.blobs;
    const StageBlobs* twin = nullptr;
    if (base.verdict == CompileVerdict::kOk && base.first_target == i) ++made.compiles;
    if (want_twin) {
      if (!wait(shader.twin)) {
        *error = "The shader build was cancelled.";
        return false;
      }
      const StageCompile& spec = jobs[shader.twin];
      twin = &spec.blobs;
      if (spec.verdict == CompileVerdict::kOk && spec.first_target == i) ++made.twin_compiles;
    }
    const StageCompile& result = want_twin ? jobs[shader.twin] : base;
    const CompileVerdict verdict = result.verdict;
    if (verdict == CompileVerdict::kStop) {
      *error = result.error;
      return false;
    }
    if (verdict == CompileVerdict::kFailed) {
      // The edited text of THIS shader does not compile: it keeps the game's own shader, one warning with dxc's first error line, and the stage goes on (local light replay-DXC).
      const std::string why = "its edited text did not compile: " + FirstErrorLine(result.error);
      made.fates.CompileFailed(source->name, key_hex, why);
      hooks.warn(FailedShaderLine(def.name, source->name, key_hex, why));
      sink.Step(source->name);
      continue;
    }

    VariantPackNewEntry entry;
    entry.variant = chain::Word(chain::FeatureBit(def.feature), 0);
    entry.flags = def.vertex ? kVariantEntryVertex : 0;
    entry.key = source->key;
    entry.vs_keys = vs_keys;
    entry.vs_features = chain::VertexNeedsOf(chain::FeatureBit(def.feature));
    entry.tone_registers = shader.tone_registers;
    entry.dxil = zero->dxil;
    entry.spirv = zero->spirv;
    made.made.push_back(std::move(entry));
    if (want_twin) {
      VariantPackNewEntry at;
      at.variant = chain::Word(chain::FeatureBit(def.feature), 1);
      at.flags = def.vertex ? kVariantEntryVertex : 0;
      at.key = source->key;
      at.vs_keys = vs_keys;
      at.vs_features = chain::VertexNeedsOf(chain::FeatureBit(def.feature));
      at.tone_registers = shader.tone_registers;
      at.dxil = twin->dxil;
      at.spirv = twin->spirv;
      made.made.push_back(std::move(at));
    }
    made.fates.Built();
    made.solo.push_back({def.feature, source->key, def.vertex, shader.spec_mask, target.shader, source});
    sink.Step(source->name);
  }
  *error = plan.error;
  return error->empty();
}

inline bool MergeVariantStages(const std::vector<StagePlan>& plans, const std::vector<StageCompile>& jobs,
                               ProgressSink& sink, const auto& wait, const StageHooks& hooks, const auto& accept) {
  for (const StagePlan& plan : plans) {
    for (const std::string& warning : plan.warnings) hooks.warn(warning);
    StageShaders made;
    std::string error;
    const bool ok = BuildStageShaders(plan, jobs, sink, wait, hooks, &made, &error);
    if (!accept(plan, ok, made, error)) return false;
  }
  return true;
}

}  // namespace larecomp::shaderpack

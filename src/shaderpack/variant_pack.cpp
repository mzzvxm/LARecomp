// LARecomp shader pack builder -- the pixel shader variant pack (see variant_pack.h).
// The HDR scene's step of the first version of this file was a port of native/tools/build_hdr_variants.py;
// the pack writer and the shader lookup are what it had, with a list of variants in front.

#include "shaderpack/variant_pack.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "native_gfx/shader_identity.h"
#include "os/file_replace.h"
#include "shaderpack/contract_checks.h"
#include "shaderpack/gbuffer_material_pack.h"
#include "shaderpack/hash.h"
#include "shaderpack/hlsl_source.h"
#include "shaderpack/log.h"
#include "shaderpack/pack_format.h"
#include "shaderpack/pack_writer.h"
#include "shaderpack/variant_chain.h"
#include "shaderpack/variant_compose.h"
#include "shaderpack/variant_overlap.h"
#include "shaderpack/variant_pack_format.h"
#include "shaderpack/variant_shader_fate.h"
#include "shaderpack/variant_stage_shaders.h"
#include "shaderpack/variants/bloom_gauss.h"
#include "shaderpack/variants/car_chrome.h"
#include "shaderpack/variants/car_chrome_city.h"
#include "shaderpack/variants/car_paint.h"
#include "shaderpack/variants/pom.h"
#include "shaderpack/variants/car_selfrefl.h"
#include "shaderpack/variants/env_map.h"
#include "shaderpack/variants/gbuffer.h"
#include "shaderpack/variants/gbuffer_cars.h"
#include "shaderpack/variants/gbuffer_day.h"
#include "shaderpack/variants/glow_neutral.h"
#include "shaderpack/variants/glow_soft.h"
#include "shaderpack/variants/headlight.h"
#include "shaderpack/variants/hdr_scene.h"
#include "shaderpack/variants/hdr_scene_views.h"
#include "shaderpack/variants/tone_curve_normal.h"
#include "shaderpack/variants/tone_capture.h"
#include "shaderpack/variants/luminance_scale.h"
#include "shaderpack/variants/reflect_marker.h"
#include "shaderpack/variants/road_mirror_blur.h"
#include "shaderpack/variants/shadow_filter.h"
#include "shaderpack/variants/ui_sharp.h"

namespace larecomp::shaderpack {

namespace {

#ifdef LARECOMP_HDR_HLSLI_EMBEDDED
const unsigned char kViewShoulder[] = {
#include "hdr_hlsli_bytes.inc"
};
#endif

// By identity first; when the game is not the retail one, by name, which has to be unique.
// The name fallback looks in every container read (the Python builder looked in the executable's
// only), so a second shader of the same name in the RPF makes it fail where the Python would not.
// The identity lookup comes first and is what decides on the retail game.
const ShaderSource* ResolveShader(const ContainerSet& set, const VariantShader& target, ShaderStage stage,
                                  std::string* error, std::vector<std::string>* warnings) {
  if (const ShaderSource* by_key = set.Find(target.key); by_key && by_key->stage == stage) return by_key;
  const ShaderSource* found = nullptr;
  size_t count = 0;
  for (const ShaderSource& shader : set.shaders) {
    if (shader.name != target.name) continue;
    ++count;
    found = &shader;
  }
  if (count != 1) {
    *error = std::format("{}: identity {} is not in the game's shaders and {} shaders have that name (need one)",
                         target.name, Hex64(target.key), count);
    return nullptr;
  }
  if (found->stage != stage) {
    *error = std::format("{} is not {} shader", target.name, stage == ShaderStage::kPixel ? "a pixel" : "a vertex");
    return nullptr;
  }
  auto warning = std::format("shader variants: {} was found by its name ({}), not by its known identity {}",
                             target.name, Hex64(found->key), Hex64(target.key));
  if (warnings) warnings->push_back(std::move(warning));
  else SHADERPACK_LOG_WARN("{}", warning);
  return found;
}

// One entry to write (the file's layout and its writer are variant_pack_format.h's).
using PackEntry = VariantPackNewEntry;

std::string PathText(const std::filesystem::path& path) {
  const auto u8 = path.u8string();  // never throws, unlike path::string() on a non-ANSI path
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string JoinProblems(const Problems& problems) {
  std::string text;
  for (const std::string& problem : problems) {
    if (!text.empty()) text += '\n';
    text += problem;
  }
  return text;
}

bool BytesContain(std::span<const uint8_t> bytes, std::string_view needle) {
  return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()).find(needle) !=
         std::string_view::npos;
}

std::string StampKey(const VariantDef& def, std::string_view what) {
  return std::string(kStampVariantsPrefix) + def.name + "_" + std::string(what);
}

// The lines that are true of this build for one variant: the version of its edits and the fingerprint of
// what else its text depends on. A variant that was tried and left out has them too (and a left_out line
// with the reason, AddLeftOutLine): the stamp says "this build's edits were tried on these game files", so
// the next start is not stale. The edits fail the same way on the same files; the failure is tried again
// when the variant's version changes (a new build with other edits) or the game files do.
void AddVariantLines(const VariantDef& def, std::vector<StampLine>* lines) {
  lines->push_back({StampKey(def, "version"), std::to_string(def.version)});
  if (def.input_xxh3 != 0) lines->push_back({StampKey(def, "input"), Hex64(def.input_xxh3)});
}

void AddLeftOutLine(const VariantDef& def, std::string_view why, std::vector<StampLine>* lines) {
  lines->push_back({StampKey(def, kStampVariantLeftOut), std::string(why)});  // informational
}

// One compile of a variant's text for the formats asked (spec: the XENOS_SPEC_CONSTANTS value, 0 for spec variant 0), and what the runtime relies
// on, read back from the blobs: for a pixel shader the colour output is there, and the coverage output (SV_Coverage / the sample mask) exactly when
// the draw is the alpha test one (spec != 0), no specialization constant; for a vertex shader the position is invariant and no fast operation reaches
// it (the checks of the main pack's vertex shaders). Once per text: the same text gives the same blobs. kFailed with *error: this text does not compile or its
// blobs break the contract (the shader loses its variant, variant_stage_shaders.h); kStop with *error: a cancel, or a compiler that cannot be used at all (dxil.dll or
// dxcompiler not usable, DXIL not signed, a blob that is not DXIL / SPIR-V: every shader would fail the same way, so the stage stops, as it always did).
CompileVerdict CompileChecked(DxcWorker& worker, const std::function<bool()>& cancelled, uint32_t formats, ShaderStage stage, const std::string& hlsl,
                              uint32_t spec, const std::string& label, std::vector<uint8_t>* dxil, std::vector<uint8_t>* spirv, std::string* error) {
  CompileRequest request;
  request.hlsl = hlsl;
  request.stage = stage;
  request.spec_constants = spec;
  request.name = label;
  const auto judged = [](const DxcStatus& status) {
    switch (status.error) {
      case DxcError::kCompileFailed: return CompileVerdict::kFailed;  // dxc rejected this HLSL (its text is the message)
      default: return CompileVerdict::kStop;                          // not found / not signed / not a blob / not possible here: not this shader's fault
    }
  };
  DxcStatus status;
  if ((formats & kDxil) != 0) {
    status = worker.CompileDxil(request, dxil);
    if (!status.ok()) {
      *error = status.message;
      return judged(status);
    }
  }
  if (cancelled()) {
    *error = "The shader build was cancelled.";
    return CompileVerdict::kStop;
  }
  if ((formats & kSpirv) != 0) {
    status = worker.CompileSpirv(request, spirv);
    if (!status.ok()) {
      *error = status.message;
      return judged(status);
    }
  }
  if (stage == ShaderStage::kPixel && !dxil->empty() && !BytesContain(*dxil, "SV_Target")) {
    *error = label + ": the DXIL has no SV_Target";
    return CompileVerdict::kFailed;
  }
  Problems problems;
  BlobContractInput blob;
  blob.name = label;
  blob.stage = stage;
  blob.variant = spec != 0 ? 1 : 0;
  blob.writes_oc0 = stage == ShaderStage::kPixel && spec != 0;
  blob.dxil = *dxil;
  blob.spirv = *spirv;
  if (!CheckBlobContract(blob, &problems)) {
    *error = JoinProblems(problems);
    return CompileVerdict::kFailed;
  }
  if (!CheckDxilNoDoubles(label, blob.variant, *dxil, &problems)) {
    *error = JoinProblems(problems);
    return CompileVerdict::kFailed;
  }
  if (stage == ShaderStage::kVertex) {
    if (!spirv->empty()) CheckSpirvPosition(label, blob.variant, *spirv, &problems);
    if (!dxil->empty()) CheckDxilPosition(worker, label, blob.variant, *dxil, &problems);
    if (!problems.empty()) {
      *error = JoinProblems(problems);
      return CompileVerdict::kFailed;
    }
  }
  return CompileVerdict::kOk;
}

bool CompileVariantStages(const VariantStepInput& input, const StartStageCompiler& start, StageCompiler& first,
                          std::vector<StageCompile>& jobs, const auto& merge) {
  std::vector<std::atomic<bool>> ready(jobs.size());
  std::atomic<size_t> next{0};
  std::atomic<bool> stop{false};
  const std::function<bool()> stopped = [&] { return stop.load(); };
  const size_t threads = std::min<size_t>(std::max(1u, input.threads), jobs.size());
  if (input.threads <= 1) {
    const std::function<bool()> cancelled = [sink = input.sink] { return sink->Cancelled(); };
    return merge([&](size_t index) {
      if (cancelled()) return false;
      if (!ready[index].load()) {
        jobs[index].verdict = first(jobs[index], cancelled);
        ready[index].store(true);
      }
      return true;
    });
  }
  const auto work = [&](std::stop_token token, StageCompiler& compile) {
    while (!token.stop_requested() && !stopped()) {
      const size_t index = next.fetch_add(1, std::memory_order_relaxed);
      if (index >= jobs.size()) break;
      StageCompile& job = jobs[index];
      try {
        job.verdict = compile(job, stopped);
      } catch (...) {
        job.exception = std::current_exception();
      }
      ready[index].store(true, std::memory_order_release);
    }
  };
  std::vector<std::jthread> pool;
  pool.reserve(threads);
  if (threads) pool.emplace_back(work, std::ref(first));
  std::string start_failure;
  try {
    for (size_t i = 1; i < threads; ++i) {
      DxcStatus status;
      auto compile = start(&status);
      if (!compile) {
        start_failure = status.message;
        break;
      }
      pool.emplace_back([&, compile = std::move(compile)](std::stop_token token) mutable { work(token, compile); });
    }
  } catch (...) {
    start_failure = "exception starting an extra worker";
  }
  if (pool.size() < threads) {
    SHADERPACK_LOG_WARN("the shader compiler could not start an extra worker: {} (continuing with {})", start_failure, pool.size());
  }
  const bool merged = merge([&](size_t index) {
    while (!input.sink->Cancelled()) {
      if (ready[index].load(std::memory_order_acquire)) {
        if (jobs[index].exception) {
          stop.store(true);
          std::rethrow_exception(jobs[index].exception);
        }
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  });
  stop.store(true);
  pool.clear();
  // A speculative compile can throw even if the merge never needed its result.
  for (const auto& job : jobs) if (job.exception) std::rethrow_exception(job.exception);
  return merged;
}

class VariantStepImpl final : public VariantStep {
 public:
  explicit VariantStepImpl(std::vector<VariantDef> variants, decltype(StageHooks::translate) translate = {},
                           StartStageCompiler start = {})
      : variants_(std::move(variants)), translate_(std::move(translate)), start_(std::move(start)) {}

  std::vector<StampLine> ExpectedStampLines() const override {
    std::vector<StampLine> lines = StepLines();
    for (const VariantDef& def : variants_) AddVariantLines(def, &lines);
    return lines;
  }

  bool NeedsRpfShaders() const override {
    // The G-buffer's material table names every shader of the game, the RPF's included (gbuffer_material_pack.h): the step always reads them.
    return true;
  }

  VariantStepResult Build(const VariantStepInput& input) override {
    VariantStepResult result;
    try {
      BuildChecked(input, &result);
    } catch (const std::exception& exception) {
      Fail(&result, std::string("the shader variants could not be built: ") + exception.what());
    } catch (...) {
      Fail(&result, "the shader variants could not be built: unknown exception");
    }
    return result;
  }

 private:
  static std::vector<StampLine> StepLines() {
    return {
        {std::string(kStampVariantsPrefix) + "step_version", std::to_string(kVariantStepVersion)},
        {std::string(kStampVariantsPrefix) + "pack_version", std::to_string(kVariantPackVersion)},
        {std::string(kStampVariantsPrefix) + "contract", std::to_string(kVariantContract)},
        // The G-buffer's material table (gbuffer_material_pack.h): hand bumped with its tables, gpu/gbuffer_material.h kMaterialRulesVersion.
        {std::string(kStampVariantsPrefix) + "gbuffer_material_version", std::to_string(GBufferMaterialRulesVersion())},
    };
  }

  static void Fail(VariantStepResult* result, std::string message) {
    result->built = false;
    result->message = std::move(message);
    result->stamp_lines.clear();
  }

  // The pixel shaders of a variant: the ones it names by identity (found by name when the game is not the
  // retail one), then every one whose name ends with one of its suffixes, in key order (the container set
  // is sorted by key), each once. False with *error when a named shader is not there.
  static bool ListTargets(const ContainerSet& set, const VariantDef& def, std::vector<Target>* targets,
                          std::string* error, std::vector<std::string>* warnings = nullptr) {
    targets->clear();
    const ShaderStage stage = def.vertex ? ShaderStage::kVertex : ShaderStage::kPixel;
    for (const VariantShader& named : def.pixel_shaders) {
      const ShaderSource* pixel = ResolveShader(set, named, stage, error, warnings);
      if (!pixel) return false;
      targets->push_back({named, pixel});
    }
    for (const std::string_view suffix : def.pixel_name_suffixes) {
      for (const ShaderSource& shader : set.shaders) {
        if (shader.stage != stage || !std::string_view(shader.name).ends_with(suffix)) continue;
        const bool have = std::any_of(targets->begin(), targets->end(),
                                      [&](const Target& target) { return target.source->key == shader.key; });
        if (!have) targets->push_back({VariantShader{shader.name, shader.key}, &shader});
      }
    }
    if (targets->empty()) {
      *error = def.vertex ? "no vertex shader of the game is one it names" : "no pixel shader of the game is one it names";
      return false;
    }
    return true;
  }

  // Resolve the vertex and target shaders, then translate and edit each target. A terminal planning
  // error is replayed after any earlier targets so an earlier compile failure still takes precedence.
  void PlanVariant(const ContainerSet& containers, const StageHooks& hooks, StagePlan* plan, std::vector<StageCompile>* jobs) const {
    const VariantDef& def = *plan->def;
    std::string* const error = &plan->error;
    if (!def.transform) {
      *error = "it has no transform";
      return;
    }
    if (def.pixel_shaders.empty() && def.pixel_name_suffixes.empty()) {
      *error = def.vertex ? "it names no vertex shader" : "it names no pixel shader";
      return;
    }
    const chain::FeatureInfo* row = chain::Find(def.feature);
    if (!row) {
      *error = std::format("its feature {} has no row in the chain's table (variant_chain.h kFeatures)", def.feature);
      return;
    }
    if (row->name != def.name || (row->stage == chain::Stage::kVertex) != def.vertex) {
      *error = std::format("its feature {} is the table's {} ({} stage), not {} ({} stage)", def.feature, row->name,
                           row->stage == chain::Stage::kVertex ? "vertex" : "pixel", def.name, def.vertex ? "vertex" : "pixel");
      return;
    }
    if (def.vertex_shaders.size() > kVariantVertexShaders) {
      *error = std::format("it names {} vertex shaders (at most {})", def.vertex_shaders.size(),
                           kVariantVertexShaders);
      return;
    }

    // 1. The vertex shaders the pixel shaders are drawn with.
    for (size_t i = 0; i < def.vertex_shaders.size(); ++i) {
      const ShaderSource* vertex =
          ResolveShader(containers, def.vertex_shaders[i], ShaderStage::kVertex, error, &plan->warnings);
      if (!vertex) return;
      plan->vs_keys[i] = vertex->key;
    }

    std::vector<Target> targets;
    if (!ListTargets(containers, def, &targets, error, &plan->warnings)) return;
    PlanStageShaders(def, *row, targets, hooks, plan, jobs, error);
  }

  // Edits that do not fit and ordinary compiler rejections leave out individual shaders. A variant
  // with none made is left out with its first failure as context. A thrown compile fails the whole
  // step before it can publish a pack or stamp lines.
  static bool SummarizeVariant(const StagePlan& plan, StageShaders& stage_shaders, std::string* note, std::string* error) {
    const VariantDef& def = *plan.def;
    ShaderFateTally& fates = stage_shaders.fates;  // what became of each shader: built, left out (by reason), failed (no variant for it)
    std::vector<PackEntry>& made = stage_shaders.made;
    if (made.empty()) {
      *error = std::format("none of its {} {} shaders is one its edits are for", plan.targets.size(), def.vertex ? "vertex" : "pixel");
      if (fates.any_failed()) *error += std::format(" ({} failed, the first: {})", fates.failed.size(), fates.failed.front());
      return false;
    }
    const uint32_t solo_word = chain::Word(chain::FeatureBit(def.feature), 0);
    const size_t shader_entries = size_t(std::count_if(made.begin(), made.end(), [&](const PackEntry& e) { return e.variant == solo_word; }));
    if (!fates.left_out.empty() || fates.any_failed() || stage_shaders.compiles != shader_entries || stage_shaders.twin_compiles != 0) {
      const size_t compiles = stage_shaders.compiles + stage_shaders.twin_compiles;
      *note = std::format("{} compile{}", compiles, compiles == 1 ? "" : "s");
      if (stage_shaders.twin_compiles != 0) *note += std::format(", {} of them for spec variant 1", stage_shaders.twin_compiles);
      *note += fates.NoteText();
    }
    return true;
  }

  // The compositions: for each shader that more than one stage made an entry for, the feature sets the chain's table allows
  // (variant_chain.h Permutations), each built like a variant: the stages applied in chain order to the translated text, compiled
  // and checked. A composition that cannot be made (a stage's anchors do not match after the stages before it, the text does not
  // compile) is left out with a warning; the stages themselves are in the pack alone. The texts are made here, in a fixed order; the
  // compiles (the cost: about 0.2 s of dxc for a lit shader's DXIL and SPIR-V) run on VariantStepInput::threads workers, one DxcWorker
  // each, and the entries are put together here in the same fixed order, so the pack does not depend on which worker finished first.
  // *compiles counts the distinct compiles done.
  void ComposePass(const VariantStepInput& input, const StageHooks& hooks, const StartStageCompiler& start, StageCompiler& first_worker,
                   const std::vector<SoloShader>& solo,
                   std::vector<PackEntry>* entries, std::vector<std::string>* left_out, size_t* composed, size_t* compiles) const {
    ProgressSink& sink = *input.sink;
    // Per shader (vertex shaders and pixel shaders have their own keys): the stages that made it alone.
    std::map<std::pair<bool, uint64_t>, std::vector<const SoloShader*>> by_shader;
    for (const SoloShader& s : solo) by_shader[{s.vertex, s.key}].push_back(&s);
    std::map<std::pair<bool, uint64_t>, chain::PermutationList> plans;
    for (const auto& [shader_key, stages] : by_shader) {
      if (stages.size() < 2) continue;
      uint32_t applicable = 0;
      for (const SoloShader* s : stages) applicable |= chain::FeatureBit(s->feature);
      chain::PermutationList plan = chain::Permutations(applicable, stages.front()->spec_mask != 0);
      if (std::any_of(plan.sets.begin(), plan.sets.end(), [](uint32_t set) { return std::popcount(set) >= 2; }) || plan.dropped != 0) {
        plans[shader_key] = std::move(plan);
      }
    }
    if (plans.empty()) return;

    // 1. The texts and the distinct compiles they need.
    struct Planned {
      uint64_t key = 0;
      bool vertex = false;
      uint32_t set = 0;
      std::string name;
      std::vector<std::pair<uint32_t, size_t>> words;  // (spec bit 0 or 1, job)
      uint32_t tone_registers = 0;
    };
    std::vector<StageCompile> jobs;
    std::map<std::string, size_t> job_of;  // by the text and the spec mask
    std::vector<Planned> planned;
    for (const auto& [shader_key, plan] : plans) {
      const SoloShader& first = *by_shader[shader_key].front();
      if (plan.dropped != 0) {
        SHADERPACK_LOG_WARN("shader variants: {} compositions of {} were left out (more than {} stages in one text or {} variants of one shader)",
                            plan.dropped, first.source->name, chain::kMaxStagesPerShader, chain::kMaxWordsPerShader);
      }
      TranslatedShader translated;
      std::string error;
      if (!hooks.translate(*first.source, &translated, &error)) {
        left_out->push_back(first.source->name + ": " + error);
        continue;
      }
      const ShaderStage stage = first.vertex ? ShaderStage::kVertex : ShaderStage::kPixel;
      for (const uint32_t set : plan.sets) {
        if (std::popcount(set) < 2) continue;
        if (sink.Cancelled()) return;
        const VariantTransformResult text = ComposeStages(variants_, set, first.shader, translated.hlsl);
        if (!text.ok) {
          const std::string why = std::format("{} with the features {:#x}: {}", first.source->name, set, text.error);
          SHADERPACK_LOG_WARN("shader variants: a composition was not built: {}", why);
          left_out->push_back(why);
          continue;
        }
        // Words: the set alone (spec 0), and its twin when the shader has a spec variant and every stage of the set has one.
        std::vector<uint32_t> specs = {0};
        if (translated.spec_mask != 0 && chain::HasTwin(set)) specs.push_back(translated.spec_mask);
        Planned plan_entry{first.key, first.vertex, set, first.source->name, {}};
        if ((set & chain::FeatureBit(kFeatureToneCurve)) != 0) {
          ToneParameterRegisters registers;
          if (!ToneParameterRegistersFromHlsl(translated.hlsl, &registers)) {
            left_out->push_back(first.source->name + ": tone parameter registers are missing or disagree between backends");
            continue;
          }
          plan_entry.tone_registers = variant_pack_detail::ToneRegisters(uint8_t(registers.white), uint8_t(registers.gamma), uint8_t(registers.brightness));
        }
        for (const uint32_t spec_mask : specs) {
          const std::string cache_key = text.hlsl + std::format("\n//spec {}", spec_mask);
          auto found = job_of.find(cache_key);
          if (found == job_of.end()) {
            StageCompile job{};
            job.hlsl = text.hlsl;
            job.stage = stage;
            job.spec = spec_mask;
            job.label = std::format("{} [{}] (features {:#x}{})", first.source->name, Hex64(first.key), set, spec_mask != 0 ? ", spec variant 1" : "");
            found = job_of.emplace(cache_key, jobs.size()).first;
            jobs.push_back(std::move(job));
          }
          plan_entry.words.emplace_back(spec_mask != 0 ? 1u : 0u, found->second);
        }
        planned.push_back(std::move(plan_entry));
      }
    }
    if (jobs.empty()) return;

    // 2. Compile on the same worker path as the solo stages.
    sink.BeginPhase("Composing the shader variants", int(jobs.size()));
    if (!CompileVariantStages(input, start, first_worker, jobs, [&](const auto& wait) {
      for (size_t i = 0; i < jobs.size(); ++i) {
        if (!wait(i)) return false;
        sink.Step(jobs[i].label);
      }
      return true;
    })) return;

    // 3. The entries, in the order the compositions were planned.
    for (const Planned& plan_entry : planned) {
      bool ok = true;
      for (const auto& [spec, job] : plan_entry.words) {
        if (jobs[job].verdict != CompileVerdict::kOk) {
          const std::string why = std::format("{} with the features {:#x}: {}", plan_entry.name, plan_entry.set, jobs[job].error);
          SHADERPACK_LOG_WARN("shader variants: a composition was not built: {}", why);
          left_out->push_back(why);
          ok = false;
          break;
        }
      }
      if (!ok) continue;
      for (const auto& [spec, job] : plan_entry.words) {
        PackEntry entry;
        entry.variant = chain::Word(plan_entry.set, spec);
        entry.flags = plan_entry.vertex ? kVariantEntryVertex : 0;
        entry.key = plan_entry.key;
        entry.vs_features = chain::VertexNeedsOf(plan_entry.set);
        entry.tone_registers = plan_entry.tone_registers;
        entry.dxil = jobs[job].blobs.dxil;
        entry.spirv = jobs[job].blobs.spirv;
        entries->push_back(std::move(entry));
      }
      ++*composed;
    }
    *compiles = size_t(std::count_if(jobs.begin(), jobs.end(), [](const StageCompile& job) { return job.verdict == CompileVerdict::kOk; }));
  }

  void BuildChecked(const VariantStepInput& input, VariantStepResult* result) const {
    const std::filesystem::path final_path = input.out_dir / kVariantPackFileName;
    // A name of its own (os/file_replace.h): another game that starts now may build the same pack in this folder.
    const std::filesystem::path temporary_path = larecomp::os::TempPathFor(final_path);
    {
      // Whatever variant pack is there was built beside a main pack that is being replaced (or from
      // older edits): it must not be read while this step runs or when it fails. Remove older versioned
      // files too; the reader refuses a file of another version.
      std::error_code ec;
      std::filesystem::remove(final_path, ec);
      std::filesystem::remove(input.out_dir / kPreviousVariantPackFileName, ec);
      std::filesystem::remove(input.out_dir / kPreviousToneVariantPackFileName, ec);
      std::filesystem::remove(input.out_dir / kLegacyHdrPackFileName, ec);
      std::filesystem::remove(input.out_dir / kLegacyVariantPackFileName, ec);
    }
    const auto fail = [&](std::string message) {
      std::error_code ec;
      std::filesystem::remove(temporary_path, ec);
      Fail(result, std::move(message));
    };

    const uint32_t formats = input.formats & (kDxil | kSpirv);
    if (!input.containers || (!input.dxc && !start_) || !input.sink) return fail("the variant step was not given its inputs");
    if (formats == 0) return fail("no shader format was asked for");
    if (variants_.empty()) return fail("this build has no shader variants");
    ProgressSink& sink = *input.sink;
    size_t shader_count = 0;
    for (const VariantDef& def : variants_) {
      std::vector<Target> targets;
      std::string ignored;
      shader_count += ListTargets(*input.containers, def, &targets, &ignored) ? targets.size()
                                                                              : def.pixel_shaders.size();
    }
    sink.BeginPhase("Preparing the shader variants", int(shader_count));

    const StartStageCompiler start = start_ ? start_ : StartStageCompiler([&](DxcStatus* status) -> StageCompiler {
      std::shared_ptr<DxcWorker> worker = input.dxc->CreateWorker(status);
      if (!worker) return {};
      return [worker = std::move(worker), formats](StageCompile& job, const std::function<bool()>& stopped) {
        return CompileChecked(*worker, stopped, formats, job.stage, job.hlsl, job.spec, job.label,
                              &job.blobs.dxil, &job.blobs.spirv, &job.error);
      };
    });
    DxcStatus status;
    StageCompiler worker = start(&status);
    if (!worker) return fail("the shader compiler could not start a worker: " + status.message);
    StageHooks hooks;
    hooks.translate = translate_ ? translate_ : [](const ShaderSource& source, TranslatedShader* out, std::string* why) {
      return TranslateContainer(source.container, out, why);
    };
    hooks.warn = [](const std::string& line) { SHADERPACK_LOG_WARN("{}", line); };

    // 1. Every variant on its own: one that cannot be made (its edit does not match this game's text, its
    // text does not compile) is left out and said so; the others still go in.
    std::vector<PackEntry> entries;
    std::vector<StampLine> variant_lines;
    std::string built_text;
    std::string left_out_text;
    std::vector<VariantTarget> made_targets;  // every (variant, shader) entry, for the overlap check
    std::vector<SoloShader> solo;             // every shader a stage made alone, for the composition pass
    const auto accept = [&](const StagePlan& plan, bool ok, StageShaders& stage_shaders, std::string& error) {
      const VariantDef& def = *plan.def;
      std::string note;
      if (ok && SummarizeVariant(plan, stage_shaders, &note, &error)) {
        auto& made = stage_shaders.made;
        const std::string failed_stamp = stage_shaders.fates.StampText();
        AddVariantLines(def, &variant_lines);
        if (!failed_stamp.empty()) variant_lines.push_back({StampKey(def, kStampVariantFailedShaders), failed_stamp});  // informational: shaders whose text the edits did not fit, which keep the game's own
        std::string keys;
        size_t shader_count_made = 0;  // the shaders, not the entries (an alpha test twin is the same shader)
        for (const PackEntry& entry : made) {
          if (entry.variant != chain::Word(chain::FeatureBit(def.feature), 0)) continue;
          if (!keys.empty()) keys += ',';
          keys += Hex64(entry.key);
          ++shader_count_made;
        }
        variant_lines.push_back({StampKey(def, kStampVariantShaders), keys});  // informational
        if (!made.empty() && made.front().vs_keys[0] != 0) {
          std::string vertex_keys;
          for (const uint64_t key : made.front().vs_keys) {
            if (key == 0) continue;
            if (!vertex_keys.empty()) vertex_keys += ',';
            vertex_keys += Hex64(key);
          }
          variant_lines.push_back({StampKey(def, kStampVariantVsKeys), vertex_keys});  // informational
        }
        if (!built_text.empty()) built_text += ", ";
        built_text += std::format("{} ({} shader{}{}{})", def.name, shader_count_made, shader_count_made == 1 ? "" : "s",
                                  note.empty() ? "" : "; ", note);
        for (PackEntry& entry : made) {
          made_targets.push_back({def.name, entry.key});
          entries.push_back(std::move(entry));
        }
        for (SoloShader& shader : stage_shaders.solo) solo.push_back(std::move(shader));
      } else {
        if (sink.Cancelled()) return false;
        SHADERPACK_LOG_WARN("the shader variant {} was not built: {}", def.name, error);
        if (!left_out_text.empty()) left_out_text += "; ";
        left_out_text += def.name + ": " + error;
        // Stamped like a built one, with the reason: a variant that cannot be made from these game files
        // would otherwise leave the stamp one line short and make every start rebuild the packs.
        AddVariantLines(def, &variant_lines);
        AddLeftOutLine(def, error, &variant_lines);
      }
      return true;
    };
    {
      std::vector<StagePlan> plans;
      std::vector<StageCompile> jobs;
      for (const VariantDef& def : variants_) {
        if (sink.Cancelled()) return fail("The shader build was cancelled.");
        auto& plan = plans.emplace_back(StagePlan{&def});
        PlanVariant(*input.containers, hooks, &plan, &jobs);
      }
      if (!CompileVariantStages(input, start, worker, jobs, [&](const auto& wait) {
            return MergeVariantStages(plans, jobs, sink, wait, hooks, accept);
          }) || sink.Cancelled()) return fail("The shader build was cancelled.");
    }
    // When no variant could be made (a game whose shader text none of the edits fit) the pack is written with
    // no entries: the renderer draws the game's own shaders and the stamp is current, instead of every start
    // translating the shaders again.

    // 1b. The compositions of the stages that edit the same shader and that the chain's table lets share a text.
    size_t composed = 0;
    size_t composed_compiles = 0;
    std::vector<std::string> composition_left_out;
    ComposePass(input, hooks, start, worker, solo, &entries, &composition_left_out, &composed, &composed_compiles);
    if (sink.Cancelled()) return fail("The shader build was cancelled.");
    variant_lines.push_back({kStampVariantsComposed, std::to_string(composed)});  // informational
    if (!composition_left_out.empty()) {
      std::string reasons;
      for (const std::string& why : composition_left_out) reasons += (reasons.empty() ? "" : "; ") + why;
      variant_lines.push_back({kStampVariantsComposedLeftOut, reasons});  // informational
    }

    // A pixel shader that two variants made an entry for and that the chain does not compose is drawn with one of them only
    // (variant_overlap.h): say so. (A pair the table composes has its composed entries from the pass above.)
    std::string overlap_text;
    for (const VariantOverlap& overlap : FindVariantOverlaps(made_targets)) {
      uint32_t set = 0;
      for (const std::string& name : overlap.variants) {
        for (const VariantDef& def : variants_) {
          if (def.name == name) set |= chain::FeatureBit(def.feature);
        }
      }
      if (chain::CanCompose(set)) continue;
      if (!overlap_text.empty()) overlap_text += "; ";
      overlap_text += DescribeVariantOverlap(overlap);
    }
    if (!overlap_text.empty()) {
      SHADERPACK_LOG_WARN("shader variants: a pixel shader is in more than one variant that the chain does not compose, and the renderer draws only one of "
                          "them per draw (variant_chain.h kFeatures composes_with): {}", overlap_text);
    }

    // 2. The file: entries in increasing (variant, pixel shader) order, under a temporary name and then
    // moved into place.
    std::sort(entries.begin(), entries.end(), [](const PackEntry& a, const PackEntry& b) {
      return variant_pack_detail::SortKey(a.vertex(), a.variant, a.key) < variant_pack_detail::SortKey(b.vertex(), b.variant, b.key);
    });
    for (size_t i = 1; i < entries.size(); ++i) {
      if (entries[i].vertex() == entries[i - 1].vertex() && entries[i].variant == entries[i - 1].variant && entries[i].key == entries[i - 1].key) {
        return fail(std::format("variant {} has two entries for the shader {}", entries[i].variant, Hex64(entries[i].key)));
      }
    }
    std::string error;
    std::vector<uint8_t> bytes;
    if (!LayOutVariantPack(entries, formats, kPackVersion, &mcla::native_gfx::Fnv1a64, &bytes, &error)) return fail(error);
    {
      std::ofstream file(temporary_path, std::ios::binary | std::ios::trunc);
      if (file) file.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
      if (file) file.flush();
      if (!file) return fail("the variant pack could not be written to " + PathText(temporary_path));
    }
    if (!CommitFile(temporary_path, final_path, &error)) return fail(error);

    // 2b. The G-buffer's material table, beside the variant pack, from the same containers (gbuffer_material_pack.h). Best effort: without it every draw takes the default
    // material word, so a failure here is a warning, not the step's.
    const MaterialTableResult material = WriteGBufferMaterialTable(*input.containers, input.out_dir);
    if (material.written) {
      SHADERPACK_LOG_INFO("G-buffer material table: {}", material.message);
    } else {
      SHADERPACK_LOG_WARN("the G-buffer material table was not written (the draws take the default material word): {}", material.message);
    }

    // 3. What it was built from: the lines of the step and of every variant that was tried, built or left out
    // (a left out one also has its reason: see AddVariantLines).
    size_t dxil_bytes = 0;
    size_t spirv_bytes = 0;
    for (const PackEntry& entry : entries) {
      dxil_bytes += entry.dxil.size();
      spirv_bytes += entry.spirv.size();
    }
    result->built = true;
    if (entries.empty()) {
      result->message = "no shader variant could be built (the game's own shaders are drawn): " + left_out_text;
    } else {
      result->message = std::format("{} shaders in the variants {}: DXIL {} bytes, SPIR-V {} bytes, {} bytes in all",
                                    entries.size(), built_text, dxil_bytes, spirv_bytes, bytes.size());
      if (composed != 0) result->message += std::format("; {} compositions ({} extra compiles)", composed, composed_compiles);
      if (!composition_left_out.empty()) result->message += std::format("; {} compositions left out", composition_left_out.size());
      if (!left_out_text.empty()) result->message += "; left out: " + left_out_text;
      if (!overlap_text.empty()) result->message += "; in more than one variant (only one is drawn): " + overlap_text;
    }
    result->message += material.written ? "; " + material.message : "; the G-buffer material table was not written: " + material.message;
    result->stamp_lines = StepLines();
    for (StampLine& line : variant_lines) result->stamp_lines.push_back(std::move(line));
    // Informational: identifies the written pack for diagnostics.
    result->stamp_lines.push_back(
        {kStampVariantsPackXxh3, Hex64(Xxh3(bytes.data(), bytes.size()))});
    SHADERPACK_LOG_INFO("shader variant pack: {}", result->message);
  }

  std::vector<VariantDef> variants_;
  decltype(StageHooks::translate) translate_;
  StartStageCompiler start_;
};

}  // namespace

std::vector<VariantDef> BuiltInVariants(std::vector<std::string>* left_out) {
  std::vector<VariantDef> variants;
  VariantDef hdr;
  std::string why;
  if (MakeHdrSceneVariant(&hdr, &why)) {
#ifdef LARECOMP_HDR_HLSLI_EMBEDDED
    AddHdrSceneViews(&hdr, std::string(reinterpret_cast<const char*>(kViewShoulder), sizeof(kViewShoulder) - 1));
#endif
    variants.push_back(std::move(hdr));
  } else if (left_out) {
    left_out->push_back("hdr_scene: " + why);
  }
  VariantDef tone;
  if (MakeToneCurveVariant(&tone, &why)) {
    variants.push_back(std::move(tone));
  } else if (left_out) {
    left_out->push_back("tone_curve: " + why);
  }
  variants.push_back(MakeToneCaptureVariant());
  variants.push_back(MakeBloomGaussVariant());
  variants.push_back(MakeEnvMapVariant());
  variants.push_back(MakeShadowFilterVariant());
  variants.push_back(MakeGlowSoftVariant());
  variants.push_back(MakeCarSelfReflVariant());
  variants.push_back(MakeCarPaintVariant());
  variants.push_back(MakePomVariant());
  variants.push_back(MakeCarChromeVariant());
  variants.push_back(MakeCarChromeCityVariant());  // a stage on the chrome's (feature 13), drawn only while the city is in the reflections
  variants.push_back(MakeLuminanceScaleVariant());
  variants.push_back(MakeRoadMirrorBlurVariant());
  variants.push_back(MakeGlowNeutralVariant());
  variants.push_back(MakeReflectMarkerVariant());
  variants.push_back(MakeUiSharpVariant());
  variants.push_back(MakeHeadlightVariant());
  VariantDef gbuffer;
  if (MakeGBufferVariant(&gbuffer, &why)) {
    variants.push_back(std::move(gbuffer));
  } else if (left_out) {
    left_out->push_back("gbuffer: " + why);
  }
  variants.push_back(MakeGBufferVsVariantAll());  // the G-buffer's vertex stage (feature 12: the day families' three and the car stage's two): needs no helper text, so it is always there
  return variants;
}

std::unique_ptr<VariantStep> CreateVariantStep(std::vector<VariantDef> variants) {
  if (variants.empty()) return nullptr;
  return std::make_unique<VariantStepImpl>(std::move(variants));
}

std::unique_ptr<VariantStep> variant_pack_detail::CreateVariantStep(std::vector<VariantDef> variants,
                                                                   decltype(StageHooks::translate) translate,
                                                                   StartStageCompiler start) {
  return std::make_unique<VariantStepImpl>(std::move(variants), std::move(translate), std::move(start));
}

std::unique_ptr<VariantStep> CreateBuiltInVariantStep(std::vector<std::string>* left_out) {
  return CreateVariantStep(BuiltInVariants(left_out));
}

}  // namespace larecomp::shaderpack

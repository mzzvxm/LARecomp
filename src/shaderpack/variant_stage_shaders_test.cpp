#include "shaderpack/variant_stage_shaders.h"
#include <iostream>

namespace sp = larecomp::shaderpack;

class Sink final : public sp::ProgressSink {
 public:
  void BeginPhase(const std::string&, int) override {}
  void Step(const std::string& name) override { steps.push_back(name); }
  void Log(sp::LogLevel, const std::string&) override {}
  bool Cancelled() const override { return false; }
  std::vector<std::string> steps;
};

int main() {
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
  const auto wait = [&](size_t) {
    while (pending != 0) {
      const size_t i = --pending;
      jobs[i].error = sources[i].name;
      jobs[i].verdict = i == 1 ? sp::CompileVerdict::kFailed :
                        i == 3 || i == 4 ? sp::CompileVerdict::kStop : sp::CompileVerdict::kOk;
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
      warnings.front().find("did not compile: 2") != std::string::npos) return 0;
  std::cerr << "Expected variant and target order, including the first stop and the failed target's warning\n";
  return 1;
}

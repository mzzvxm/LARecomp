#include "cpu_requirements.h"

#include <cstdlib>
#include <string>

using namespace larecomp::cpu;

#define CHECK(condition) do { if (!(condition)) std::abort(); } while (false)

static std::string Missing(const CpuState& cpu, CpuLevel level) {
  std::string result;
  CheckLevel(cpu, level, [&](const char* name, bool os) {
    result += name;
    result += os ? "(OS);" : ";";
  });
  return result;
}

int main() {
  const CpuState full{0xffffffffu, 0xffffffffu, 0xffffffffu, 0xe6};
  CHECK(Missing(full, CpuLevel::Baseline).empty());
  CHECK(Missing(full, CpuLevel::V3).empty());
  CHECK(Missing(full, CpuLevel::V4).empty());
  auto no_avx512_state = full;
  no_avx512_state.xcr0 = 0x6;
  CHECK(Missing(no_avx512_state, CpuLevel::V3).empty());
  CHECK(Missing(no_avx512_state, CpuLevel::V4).find("AVX512F(OS)") != std::string::npos);
  auto no_bmi2 = full;
  no_bmi2.leaf7_ebx &= ~(uint32_t{1} << 8);
  CHECK(Missing(no_bmi2, CpuLevel::V3).find("BMI2;") != std::string::npos);
  auto no_sse42 = full;
  no_sse42.leaf1_ecx &= ~(uint32_t{1} << 20);
  CHECK(Missing(no_sse42, CpuLevel::Baseline).find("SSE4.2;") != std::string::npos);
  auto no_osxsave = full;
  no_osxsave.leaf1_ecx &= ~(uint32_t{1} << 27);
  CHECK(Missing(no_osxsave, CpuLevel::V3).find("AVX(OS)") != std::string::npos);
  auto vbmi = full;
  vbmi.leaf7_ecx = 1u << 1;
  int missing = 0;
  CheckFeature(vbmi, "avx512vbmi", [&](std::string_view, bool) { ++missing; });
  CHECK(missing == 0);
  vbmi.leaf7_ecx = 0;
  CheckFeature(vbmi, "avx512vbmi", [&](std::string_view name, bool os) {
    CHECK(name == "avx512vbmi" && !os);
    ++missing;
  });
  CHECK(missing == 1);
  CheckFeature(vbmi, "unmapped", [&](std::string_view, bool) { ++missing; });
  CHECK(missing == 2);
  auto pku = full;
  pku.leaf7_ecx = 1u << 3;
  CheckFeature(pku, "pku", [&](std::string_view name, bool os) {
    CHECK(name == "pku" && os);
    ++missing;
  });
  CHECK(missing == 3);
  pku.leaf7_ecx |= 1u << 4;
  CheckFeature(pku, "pku", [&](std::string_view, bool) { ++missing; });
  CHECK(missing == 3);
  auto combined = no_bmi2;
  combined.leaf7_ecx = 0;  // VBMI is absent too.
  std::string union_missing;
  CheckRequirements(combined, CpuLevel::V3, "-avx512vbmi2,+avx512vbmi",
                    [&](std::string_view name, bool os) {
    union_missing += name;
    union_missing += os ? "(OS);" : ";";
  });
  CHECK(union_missing.find("BMI2;") != std::string::npos);
  CHECK(union_missing.find("avx512vbmi;") != std::string::npos);
  CHECK(union_missing.find("avx512vbmi2") == std::string::npos);
  constexpr std::string_view excluded = "-xsaves,-shstk,-uintr,-enqcmd,-sgx,-kl,-widekl,-pconfig,-invpcid,-wbnoinvd,-hreset,-rdpru,-usermsr,-waitpkg,-amx-tile,-amx-int8,-amx-bf16,-amx-fp16,-amx-fp8,-amx-complex,-amx-avx512,-amx-movrs";
  auto without_excluded = full;
  without_excluded.leaf1_edx = without_excluded.leaf7_ecx = without_excluded.leaf7_edx = 0xffffffffu;
  without_excluded.leaf7_1_eax = without_excluded.ext_edx = without_excluded.ext8_ebx = 0xffffffffu;
  without_excluded.leafd_1_eax = without_excluded.leaf14_ebx = 0xffffffffu;
  const auto excluded_names = std::string(",") + std::string(excluded) + ",";
  for (const auto& feature : kFeatures) {
    if (excluded_names.find(",-" + std::string(feature.name) + ",") != std::string::npos)
      (without_excluded.*feature.reg) &= ~(uint32_t{1} << feature.bit);
  }
  std::string excluded_missing;
  const auto usable = std::string(excluded) + ",+avx,+avx2,+fma,+avx512f,+avx512vbmi";
  CheckRequirements(without_excluded, CpuLevel::Baseline, usable,
                    [&](std::string_view name, bool) { excluded_missing += name; });
  CHECK(excluded_missing.empty());
  auto fsgsbase = full;
  CheckFeature(fsgsbase, "fsgsbase", [&](std::string_view name, bool os) {
    CHECK(name == "fsgsbase" && os);
    ++missing;
  });
  CHECK(missing == 4);
  fsgsbase.os_fsgsbase = true;
  CheckFeature(fsgsbase, "fsgsbase", [&](std::string_view, bool) { ++missing; });
  CHECK(missing == 4);
  auto ptwrite = full;
  CheckFeature(ptwrite, "ptwrite", [&](std::string_view name, bool os) {
    CHECK(name == "ptwrite" && !os);
    ++missing;
  });
  CHECK(missing == 5);
  ptwrite.leaf14_ebx = 1u << 4;
  CheckFeature(ptwrite, "ptwrite", [&](std::string_view, bool) { ++missing; });
  CHECK(missing == 5);
  ptwrite.leaf7_ebx &= ~(1u << 25);
  CheckFeature(ptwrite, "ptwrite", [&](std::string_view, bool) { ++missing; });
  CHECK(missing == 6);
}

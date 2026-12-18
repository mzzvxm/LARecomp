#include "cpu_requirements.h"

#include <cstdlib>
#include <initializer_list>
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
  constexpr std::string_view excluded = "-xsaves,-shstk,-uintr,-enqcmd,-sgx,-kl,-widekl,-pconfig,-invpcid,-wbnoinvd,-hreset,-rdpru,-usermsr,-waitpkg,-lwp,-fsgsbase,-ptwrite,-amx-tile,-amx-int8,-amx-bf16,-amx-fp16,-amx-fp8,-amx-complex,-amx-avx512,-amx-movrs";
  auto without_excluded = full;
  without_excluded.leaf1_edx = without_excluded.leaf7_ecx = without_excluded.leaf7_edx = 0xffffffffu;
  without_excluded.leaf7_1_eax = without_excluded.ext_edx = without_excluded.ext8_ebx = 0xffffffffu;
  without_excluded.leafd_1_eax = without_excluded.leaf14_ebx = 0xffffffffu;
  without_excluded.leaf7_ebx &= ~((1u << 0) | (1u << 2) | (1u << 10) | (1u << 25));
  without_excluded.leaf7_ecx &= ~((1u << 5) | (1u << 7) | (1u << 23) | (1u << 29));
  without_excluded.leaf7_edx &= ~((1u << 5) | (1u << 18) | (1u << 22) | (1u << 24) | (1u << 25));
  without_excluded.leaf7_1_eax &= ~(1u << 22);
  without_excluded.extended_ecx &= ~(1u << 15);
  without_excluded.ext8_ebx &= ~((1u << 4) | (1u << 9));
  without_excluded.leafd_1_eax &= ~(1u << 3);
  without_excluded.leaf14_ebx &= ~(1u << 4);
  std::string excluded_missing;
  const auto usable = std::string(excluded) + ",+avx,+avx2,+fma,+avx512f,+avx512vbmi";
  CheckRequirements(without_excluded, CpuLevel::Baseline, usable,
                    [&](std::string_view name, bool) { excluded_missing += name; });
  CHECK(excluded_missing.empty());
  auto all_bits = full;
  all_bits.leaf1_edx = all_bits.leaf7_ecx = all_bits.leaf7_edx = 0xffffffffu;
  all_bits.leaf7_1_eax = all_bits.leaf7_1_edx = all_bits.ext_edx = 0xffffffffu;
  all_bits.ext8_ebx = all_bits.leafd_1_eax = all_bits.leaf14_ebx = all_bits.ext21_eax = 0xffffffffu;
  all_bits.xcr0 = ~uint64_t{0};
  for (const auto name : {"xsaves", "shstk", "hreset", "invpcid", "wbnoinvd",
                          "rdpru", "waitpkg", "lwp", "fsgsbase", "ptwrite"}) {
    int refused = 0;
    CheckFeature(all_bits, name, [&](std::string_view, bool) { ++refused; });
    CHECK(refused == 1);
  }
  // Every newly supported bit must both admit a matching state and reject its absence.
  const Feature expected[] = {
    {"sha512", &CpuState::leaf7_1_eax, 0, 0x6}, {"sm3", &CpuState::leaf7_1_eax, 1, 0x6},
    {"sm4", &CpuState::leaf7_1_eax, 2, 0x6}, {"raoint", &CpuState::leaf7_1_eax, 3, 0},
    {"cmpccxadd", &CpuState::leaf7_1_eax, 7, 0}, {"avxifma", &CpuState::leaf7_1_eax, 23, 0x6},
    {"avxvnniint8", &CpuState::leaf7_1_edx, 4, 0x6}, {"avxneconvert", &CpuState::leaf7_1_edx, 5, 0x6},
    {"avxvnniint16", &CpuState::leaf7_1_edx, 10, 0x6}, {"prefetchi", &CpuState::leaf7_1_edx, 14, 0},
  };
  for (const auto& feature : expected) {
    const auto name = feature.name;
    CpuState state{};
    state.leaf1_ecx = (1u << 27) | (1u << 28);
    state.xcr0 = 0xe6;
    state.*(feature.reg) |= 1u << feature.bit;
    int refused = 0;
    CheckFeature(state, name, [&](std::string_view, bool) { ++refused; });
    CHECK(refused == 0);
    state.*(feature.reg) &= ~(1u << feature.bit);
    CheckFeature(state, name, [&](std::string_view, bool) { ++refused; });
    CHECK(refused == 1);
    if (feature.xcr0) {
      state.*(feature.reg) |= 1u << feature.bit;
      state.xcr0 = 0;
      CheckFeature(state, name, [&](std::string_view, bool os) { CHECK(os); ++refused; });
      CHECK(refused == 2);
      state.xcr0 = 0xe6;
      state.leaf1_ecx &= ~(1u << 28);
      CheckFeature(state, name, [&](std::string_view, bool os) { CHECK(!os); ++refused; });
      CHECK(refused == 3);
    }
  }
  CpuState amd_prefetch{};
  amd_prefetch.ext21_eax = 1u << 20;
  CheckFeature(amd_prefetch, "prefetchi", [&](std::string_view, bool) { std::abort(); });
  CpuState trace{};
  int trace_reads = 0;
  auto read_trace = [&]() { ++trace_reads; return 123u; };
  DetectTraceState(trace, 0x14, read_trace);
  CHECK(trace_reads == 0 && trace.leaf14_ebx == 0);
  trace.leaf7_ebx = 1u << 25;
  DetectTraceState(trace, 0x13, read_trace);
  CHECK(trace_reads == 0 && trace.leaf14_ebx == 0);
  DetectTraceState(trace, 0x14, read_trace);
  CHECK(trace_reads == 1 && trace.leaf14_ebx == 123);
  // Exercise both outcomes for every mapped bit, including features absent on this host.
  for (const auto& feature : kFeatures) {
    CpuState state{};
    state.leaf1_ecx = (1u << 27) | (1u << 28);
    state.leaf7_ecx = 1u << 4;  // OSPKE, when testing PKU.
    state.xcr0 = 0xe7;
    state.*(feature.reg) |= 1u << feature.bit;
    int refused = 0;
    CheckFeature(state, feature.name, [&](std::string_view, bool) { ++refused; });
    CHECK(refused == 0);
    state.*(feature.reg) &= ~(1u << feature.bit);
    CheckFeature(state, feature.name, [&](std::string_view, bool) { ++refused; });
    CHECK(refused == 1);
  }
}

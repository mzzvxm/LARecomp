#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace larecomp::cpu {

// Raw CPU information is separate from detection so the startup check can be tested on any host.
struct CpuState {
  uint32_t leaf1_ecx = 0;
  uint32_t leaf7_ebx = 0;
  uint32_t extended_ecx = 0;
  uint64_t xcr0 = 0;
  uint32_t leaf1_edx = 0, leaf7_ecx = 0, leaf7_edx = 0, leaf7_1_eax = 0, leaf7_1_edx = 0;
  uint32_t ext_edx = 0, ext8_ebx = 0, leafd_1_eax = 0, leaf14_ebx = 0;
  uint32_t ext21_eax = 0;
};

// Processor Trace leaf 14h is only defined when leaf 7 advertises the parent.
template <typename Read>
void DetectTraceState(CpuState& cpu, uint32_t max_leaf, Read read_ebx) {
  if (max_leaf >= 0x14 && (cpu.leaf7_ebx & (uint32_t{1} << 25))) cpu.leaf14_ebx = read_ebx();
}

enum class CpuLevel { Baseline, V3, V4 };

struct Requirement {
  const char* name;
  uint32_t CpuState::*reg;
  uint32_t bit;
  CpuLevel minimum;
  uint64_t xcr0;
};

inline constexpr Requirement kLevelRequirements[] = {
    {"SSE3", &CpuState::leaf1_ecx, 0, CpuLevel::Baseline, 0},
    {"SSSE3", &CpuState::leaf1_ecx, 9, CpuLevel::Baseline, 0},
    {"CMPXCHG16B", &CpuState::leaf1_ecx, 13, CpuLevel::Baseline, 0},
    {"SSE4.1", &CpuState::leaf1_ecx, 19, CpuLevel::Baseline, 0},
    {"SSE4.2", &CpuState::leaf1_ecx, 20, CpuLevel::Baseline, 0},
    {"POPCNT", &CpuState::leaf1_ecx, 23, CpuLevel::Baseline, 0},
    {"LAHF/SAHF", &CpuState::extended_ecx, 0, CpuLevel::Baseline, 0},
    {"AVX", &CpuState::leaf1_ecx, 28, CpuLevel::V3, 0x6},
    {"FMA", &CpuState::leaf1_ecx, 12, CpuLevel::V3, 0x6},
    {"F16C", &CpuState::leaf1_ecx, 29, CpuLevel::V3, 0x6},
    {"MOVBE", &CpuState::leaf1_ecx, 22, CpuLevel::V3, 0},
    {"BMI1", &CpuState::leaf7_ebx, 3, CpuLevel::V3, 0},
    {"AVX2", &CpuState::leaf7_ebx, 5, CpuLevel::V3, 0x6},
    {"BMI2", &CpuState::leaf7_ebx, 8, CpuLevel::V3, 0},
    {"LZCNT", &CpuState::extended_ecx, 5, CpuLevel::V3, 0},
    {"AVX512F", &CpuState::leaf7_ebx, 16, CpuLevel::V4, 0xe6},
    {"AVX512DQ", &CpuState::leaf7_ebx, 17, CpuLevel::V4, 0xe6},
    {"AVX512CD", &CpuState::leaf7_ebx, 28, CpuLevel::V4, 0xe6},
    {"AVX512BW", &CpuState::leaf7_ebx, 30, CpuLevel::V4, 0xe6},
    {"AVX512VL", &CpuState::leaf7_ebx, 31, CpuLevel::V4, 0xe6},
};

struct Feature {
  std::string_view name;
  uint32_t CpuState::*reg;
  uint32_t bit;
  uint64_t xcr0;
};

inline constexpr Feature kFeatures[] = {
#define CPU_FEATURE(name, reg, bit, state) {name, &CpuState::reg, bit, state},
#include "cpu_features.inc"
#undef CPU_FEATURE
};

template <typename Report>
void CheckFeature(const CpuState& cpu, std::string_view name, Report report) {
  for (const auto& feature : kFeatures) {
    if (feature.name != name) continue;
    const bool cpu_has = (((cpu.*feature.reg) & (uint32_t{1} << feature.bit)) != 0 ||
                          (name == "prefetchi" && (cpu.ext21_eax & (uint32_t{1} << 20)))) &&
                         (!(feature.xcr0 & 0x6) || (cpu.leaf1_ecx & (uint32_t{1} << 28)));
    const bool os_has_xcr0 = !feature.xcr0 ||
                             ((cpu.leaf1_ecx & (uint32_t{1} << 27)) &&
                              (cpu.xcr0 & feature.xcr0) == feature.xcr0);
    // OSPKE reports that the OS enabled protection keys in CR4.
    const bool os_has = os_has_xcr0 && (name != "pku" || (cpu.leaf7_ecx & (uint32_t{1} << 4)));
    if (!cpu_has || !os_has) report(name, cpu_has && !os_has);
    return;
  }
  report(name, false);  // Fail closed if a manifest and this guard ever disagree.
}

// Calls report once for every missing feature, including unavailable OS register state.
template <typename Report>
void CheckLevel(const CpuState& cpu, CpuLevel level, Report report) {
  for (const auto& requirement : kLevelRequirements) {
    if (requirement.minimum > level) continue;
    const bool cpu_has = ((cpu.*requirement.reg) & (uint32_t{1} << requirement.bit)) != 0;
    const bool os_has = !requirement.xcr0 ||
                        ((cpu.leaf1_ecx & (uint32_t{1} << 27)) &&
                         (cpu.xcr0 & requirement.xcr0) == requirement.xcr0);
    if (!cpu_has || !os_has) report(requirement.name, cpu_has && !os_has);
  }
}

// Check both the package level and every enabled translated-code feature.
template <typename Report>
void CheckRequirements(const CpuState& cpu, CpuLevel level, std::string_view features, Report report) {
  CheckLevel(cpu, level, [&](const char* name, bool os) { report(std::string_view(name), os); });
  while (!features.empty()) {
    const auto end = features.find(',');
    const auto feature = features.substr(0, end);
    if (!feature.empty() && feature.front() == '+') CheckFeature(cpu, feature.substr(1), report);
    if (end == std::string_view::npos) break;
    features.remove_prefix(end + 1);
  }
}

}  // namespace larecomp::cpu

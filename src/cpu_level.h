#pragma once

// The CPU level this build was compiled for (CMake option LARECOMP_CPU_LEVEL) and what the CPU it
// runs on reports. cpu_guard.cpp is compiled without the level's -march flag (it has to run on any
// x86-64 CPU), so these can be called from anywhere.

#include <string>

namespace larecomp::cpu {

// Package level and the separate translated-code target, including its signed Clang feature list.
const char* BuiltLevel();
const char* BuiltTranslatedCpu();
const char* BuiltTranslatedFeatures();
const char* BuiltTranslatedFallback();

// The features the CPU reports, as one line of text for the log: "<vendor>; avx2 fma ...; ...".
// "AVX" is only listed when the OS has enabled the AVX register state too.
std::string DescribeFeatures();

}  // namespace larecomp::cpu

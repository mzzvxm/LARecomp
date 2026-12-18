# The launcher calls this before computing the build key. Use the same resolver
# as configure so its effective target and fallback cannot drift from the build.
cmake_minimum_required(VERSION 3.25)
if(NOT DEFINED CMAKE_CXX_COMPILER OR NOT DEFINED LARECOMP_CPU_LEVEL)
    message(FATAL_ERROR "The compiler and package CPU level are required")
endif()
set(CMAKE_CXX_COMPILER_ID Clang)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
include("${CMAKE_CURRENT_LIST_DIR}/TranslatedCpu.cmake")
larecomp_validate_cpu_level("${LARECOMP_CPU_LEVEL}")
larecomp_resolve_translated_cpu(native "${CMAKE_CURRENT_LIST_DIR}/../src/cpu_features.inc"
    _cpu _features _flags _fallback _requested)
string(JOIN "," _feature_text ${_features})
message(STATUS "LARECOMP_PROBE_REQUESTED=${_requested}")
message(STATUS "LARECOMP_PROBE_CPU=${_cpu}")
message(STATUS "LARECOMP_PROBE_FEATURES=${_feature_text}")
message(STATUS "LARECOMP_PROBE_FALLBACK=${_fallback}")

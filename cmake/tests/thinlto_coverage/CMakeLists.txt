cmake_minimum_required(VERSION 3.25)
project(thinlto_target_coverage LANGUAGES C CXX)

set(LARECOMP_LTO OFF CACHE BOOL "")
include("${CMAKE_CURRENT_LIST_DIR}/../../ThinLto.cmake")

function(larecomp_thinlto_cache_options target scope)
endfunction()

set(LARECOMP_LTO ON)
set(_lto_jobs 4)
add_library(larecomp_game OBJECT dummy.cpp)
add_library(larecomp_xess_loader STATIC dummy.cpp)
add_library(larecomp_cpuguard OBJECT dummy.cpp)
add_subdirectory(thirdparty)

larecomp_apply_thinlto_project_targets("${CMAKE_SOURCE_DIR}")

foreach(_target IN ITEMS larecomp_game larecomp_xess_loader)
    get_target_property(_options "${_target}" COMPILE_OPTIONS)
    if(NOT _options MATCHES "-flto=thin")
        message(FATAL_ERROR "${_target} did not get the ThinLTO compile option")
    endif()
    if(NOT _options MATCHES "COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX")
        message(FATAL_ERROR "${_target} does not include C, C++, Objective-C and Objective-C++")
    endif()
endforeach()

foreach(_target IN ITEMS larecomp_cpuguard larecomp_native)
    get_target_property(_options "${_target}" COMPILE_OPTIONS)
    if(_options MATCHES "-flto=thin")
        message(FATAL_ERROR "${_target} must remain native")
    endif()
endforeach()

message(STATUS "ThinLTO target coverage passed")

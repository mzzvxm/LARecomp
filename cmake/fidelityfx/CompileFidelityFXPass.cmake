cmake_minimum_required(VERSION 3.25)

# Match the Vulkan backend's immutable sampler slots and keep the other descriptor classes disjoint.
set(arguments -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fspv-use-unknown-image-format
    -fvk-u-shift 128 all -fvk-b-shift 256 all -fvk-s-shift 320 all -T cs_6_6 -E CS
    -DFFX_GPU=1 -DFFX_HLSL=1 -DFFX_HLSL_SM=66 "-DFFX_HALF=${precision}"
    -DFFX_SPD_NO_WAVE_OPERATIONS=1
    -DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2
    -DFFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1)
if(precision)
    list(APPEND arguments -enable-16bit-types)
endif()
foreach(dir IN LISTS includes)
    list(APPEND arguments -I "${dir}")
endforeach()

set(work "${header}.work")
file(MAKE_DIRECTORY "${work}")
list(LENGTH options option_count)
math(EXPR last "(1 << ${option_count}) - 1")
foreach(key RANGE ${last})
    set(defines "")
    set(bit 0)
    set(compiled_key 0)
    foreach(option IN LISTS options)
        math(EXPR value "(${key} >> ${bit}) & 1")
        math(EXPR compiled_key "${compiled_key} | (${value} << ${bit})")
        list(APPEND defines "-D${option}=${value}")
        math(EXPR bit "${bit} + 1")
    endforeach()
    # The accessor build checks the SDK bitfield order separately from these DXC defines.
    if(NOT compiled_key EQUAL key)
        message(FATAL_ERROR "FidelityFX: permutation ${key} has option bits for ${compiled_key}")
    endif()
    set(spv "${work}/${key}.spv")
    execute_process(COMMAND ${compiler} ${arguments} ${defines} -Fo "${spv}" "${shader}"
        RESULT_VARIABLE status)
    if(NOT status STREQUAL "0")
        message(FATAL_ERROR "FidelityFX: DXC failed for ${name}, permutation ${key} (${status})")
    endif()
    list(APPEND intermediates "${spv}")
endforeach()

execute_process(COMMAND "${generator}" "${header}.part" "${name}" "${work}" ${options}
    COMMAND_ERROR_IS_FATAL ANY)
file(RENAME "${header}.part" "${header}")
file(REMOVE ${intermediates})

# DXC's SPIR-V backend ignores the HLSL WaveSize attribute. The SDK's Vulkan backend
# reports shader model 5.1, below the provider's 6.6 gate for selecting wave64.
# Supply the accessor's complete set of header names using the same portable SPIR-V.
file(CONFIGURE OUTPUT "${wave_header}" CONTENT
"#pragma once
#include \"@name@_permutations.h\"
using @wave_name@_PermutationKey = @name@_PermutationKey;
static constexpr auto& g_@wave_name@_IndirectionTable = g_@name@_IndirectionTable;
static const auto& g_@wave_name@_PermutationInfo = g_@name@_PermutationInfo;
" @ONLY)

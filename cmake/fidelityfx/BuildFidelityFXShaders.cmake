# The Vulkan upscaler uses the SDK's analytical HLSL passes and blob lookup.
set(ffx_output "${CMAKE_CURRENT_BINARY_DIR}/fidelityfx-shaders")
set(ffx_vendor "${LARECOMP_FFX_LINUX_KIT}")
set(ffx_gpu "${ffx_vendor}/upscalers/fsr3/include/gpu")
set(ffx_internal "${ffx_vendor}/upscalers/fsr3/internal")
set(ffx_accessor "${ffx_internal}/ffx_fsr3upscaler_shaderblobs.cpp")
set(ffx_callbacks "${ffx_gpu}/fsr3upscaler/ffx_fsr3upscaler_callbacks_hlsl.h")
set(ffx_script "${CMAKE_CURRENT_LIST_DIR}/CompileFidelityFXPass.cmake")
get_filename_component(ffx_dxc_lib "${LARECOMP_DXC_LINUX_LIB}" DIRECTORY)

# The HLSL uses formatless UAVs except the two R32_UINT resources used by image atomics.
# Give DXC their formats in a build-tree copy. The SDK's source cache stays intact.
set(ffx_overlay "${ffx_output}/include")
set(ffx_override "${ffx_overlay}/fsr3upscaler/ffx_fsr3upscaler_callbacks_hlsl.h")
file(READ "${ffx_callbacks}" callbacks)
set(atomics "((globallycoherent )?RWTexture2D<FfxUInt32>[ \t]+(rw_reconstructed_previous_nearest_depth|rw_spd_global_atomic)[ \t])")
string(REGEX MATCHALL "${atomics}" atomic_declarations "${callbacks}")
list(LENGTH atomic_declarations atomic_count)
if(NOT atomic_count EQUAL 2)
    message(FATAL_ERROR "FidelityFX: expected two typed atomic UAV declarations")
endif()
string(REGEX REPLACE "${atomics}" "[[vk::image_format(\"r32ui\")]] \\1" callbacks "${callbacks}")
# The overlay lives outside the SDK tree, so find the core header via DXC's include path.
set(core_include "../../../../../api/internal/gpu/ffx_core.h")
string(FIND "${callbacks}" "${core_include}" core_offset)
if(core_offset EQUAL -1)
    message(FATAL_ERROR "FidelityFX: expected the SDK core include in the shader callbacks")
endif()
string(REPLACE "${core_include}" "ffx_core.h" callbacks "${callbacks}")
file(CONFIGURE OUTPUT "${ffx_override}" CONTENT "${callbacks}" @ONLY)

file(STRINGS "${ffx_accessor}" includes REGEX "^#include <ffx_fsr3upscaler_.*_permutations\\.h>")
file(READ "${ffx_accessor}" accessor)
string(REGEX MATCHALL "key\\.FFX_FSR3UPSCALER_OPTION_[A-Z0-9_]+" key_fields "${accessor}")
string(REPLACE "key." "" options "${key_fields}")
set(passes "")
foreach(line IN LISTS includes)
    string(REGEX REPLACE "^#include <(ffx_fsr3upscaler_.*_pass)(_wave64)?(_16bit)?_permutations\\.h>$" "\\1" pass "${line}")
    list(APPEND passes "${pass}")
endforeach()
list(REMOVE_DUPLICATES passes)
list(LENGTH includes include_count)
list(LENGTH passes pass_count)
list(LENGTH options option_count)
if(NOT include_count EQUAL 40 OR NOT pass_count EQUAL 10 OR NOT option_count EQUAL 6)
    message(FATAL_ERROR "FidelityFX: unexpected upscaler permutation lookup in SDK")
endif()
list(TRANSFORM includes REPLACE "^#include <(.*)>$" "\\1")

add_executable(larecomp_ffx_shader_tables "${CMAKE_CURRENT_LIST_DIR}/ffx_shader_tables.cpp")
target_compile_features(larecomp_ffx_shader_tables PRIVATE cxx_std_20)
set_target_properties(larecomp_ffx_shader_tables PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${ffx_output}")

# Every pass goes through DXC's SPIR-V validator with validation left enabled.
# The verified source files are configure dependencies. The pass header inputs are also
# build dependencies so a new pin or SDK include rebuilds the dependent shader tables.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ffx_accessor}" "${ffx_callbacks}")
set(ffx_inputs ${LARECOMP_FFX_LINUX_SHADER_HEADERS})
set(ffx_headers "")
foreach(pass IN LISTS passes)
    set(shader "${ffx_internal}/shaders/${pass}.hlsl")
    foreach(precision RANGE 0 1)
        set(suffix "")
        if(precision)
            set(suffix "_16bit")
        endif()
        set(name "${pass}${suffix}")
        set(wave_name "${pass}_wave64${suffix}")
        if(NOT "${name}_permutations.h" IN_LIST includes OR
           NOT "${wave_name}_permutations.h" IN_LIST includes)
            message(FATAL_ERROR "FidelityFX: SDK lookup is missing a shader family for ${name}")
        endif()
        set(header "${ffx_output}/${name}_permutations.h")
        set(wave_header "${ffx_output}/${wave_name}_permutations.h")
        list(APPEND ffx_headers "${header}" "${wave_header}")
        add_custom_command(OUTPUT "${header}" "${wave_header}"
            COMMAND "${CMAKE_COMMAND}"
                "-Dcompiler=${CMAKE_COMMAND};-E;env;LD_LIBRARY_PATH=${ffx_dxc_lib};${LARECOMP_DXC_LINUX_TOOL}" "-Dshader=${shader}"
                "-Dincludes=${ffx_overlay};${ffx_gpu};${ffx_gpu}/fsr3upscaler;${ffx_vendor}/api/internal/gpu"
                "-Dgenerator=$<TARGET_FILE:larecomp_ffx_shader_tables>"
                "-Doptions=${options}" "-Dprecision=${precision}" "-Dname=${name}"
                "-Dwave_name=${wave_name}" "-Dheader=${header}" "-Dwave_header=${wave_header}"
                -P "${ffx_script}"
            DEPENDS "${shader}" "${ffx_override}" ${ffx_inputs} "${ffx_script}" larecomp_ffx_shader_tables
            COMMENT "Compiling FidelityFX Vulkan shaders for ${name}"
            VERBATIM)
    endforeach()
endforeach()
add_custom_target(larecomp_ffx_linux_shaders DEPENDS ${ffx_headers})
add_dependencies(larecomp_gpu larecomp_ffx_linux_shaders)

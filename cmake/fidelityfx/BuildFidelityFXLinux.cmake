# Build the analytical Vulkan provider from the verified source inventory.
function(ffx_replace text before after)
    string(FIND "${${text}}" "${before}" offset)
    if(offset EQUAL -1)
        message(FATAL_ERROR "FidelityFX: ${text} overlay expected ${before}")
    endif()
    string(REPLACE "${before}" "${after}" patched "${${text}}")
    set(${text} "${patched}" PARENT_SCOPE)
endfunction()

set(ffx_host "${ffx_output}/host/Kits/FidelityFX")
foreach(path IN LISTS LARECOMP_FFX_LINUX_PINNED_FILES)
    string(REGEX REPLACE "^Kits/FidelityFX/" "" rel "${path}")
    if(NOT rel MATCHES "^(backend/vk/ffx_vk.cpp|upscalers/fsr3/internal/ffx_provider_fsr3upscale.cpp|api/internal/ffx_provider.h|upscalers/fsr3/include/ffx_fsr3upscaler.h)$")
        configure_file("${ffx_vendor}/${rel}" "${ffx_host}/${rel}" COPYONLY)
    endif()
endforeach()
set(ffx_backend "${ffx_host}/backend/vk")
set(ffx_effect "${ffx_host}/upscalers/fsr3/internal")
file(READ "${ffx_vendor}/api/internal/ffx_provider.h" provider_header)
# The Linux module supplies its own registry and does not link the SDK dispatcher.
string(FIND "${provider_header}" "ffxProvider* GetProvider(" registry)
if(registry EQUAL -1)
    message(FATAL_ERROR "FidelityFX: expected the SDK provider registry declaration")
endif()
string(SUBSTRING "${provider_header}" 0 "${registry}" provider_header)
file(CONFIGURE OUTPUT "${ffx_host}/api/internal/ffx_provider.h" CONTENT "${provider_header}" @ONLY)
file(READ "${ffx_vendor}/upscalers/fsr3/include/ffx_fsr3upscaler.h" context_header)
# Linux wchar_t increases the size of AMD's internal resource records.
ffx_replace(context_header "(FFX_SDK_DEFAULT_CONTEXT_SIZE)" "(2 * FFX_SDK_DEFAULT_CONTEXT_SIZE)")
file(CONFIGURE OUTPUT "${ffx_effect}/../include/ffx_fsr3upscaler.h" CONTENT "${context_header}" @ONLY)
file(READ "${ffx_vendor}/backend/vk/ffx_vk.cpp" backend)
# Resolve Vulkan loader functions privately because the game exports volk's function pointers.
string(REGEX REPLACE "(^|[^.>a-zA-Z_])(vk[A-Z][a-zA-Z0-9]+)\\(" "\\1FFX_VK(\\2)(" patched_backend "${backend}")
if(patched_backend STREQUAL backend)
    message(FATAL_ERROR "FidelityFX: expected Vulkan calls in the SDK backend")
endif()
set(backend "${patched_backend}")
# Use the device proc-address callback from the game instead of the global symbol.
ffx_replace(backend "= vkGetDeviceProcAddr;" "= nullptr;")
# Linux builds raw SPIR-V, so the blob path has no decompressor dependency.
ffx_replace(backend "#include \"../../api/internal/ffx_blob_decompress.h\"" "")
ffx_replace(backend "ffxDecompressShaderBlob(pShaderBlob->data, pShaderBlob->size, shaderCodeScratch, &shaderCodeData, &shaderCodeSize);"
                    "shaderCodeData = pShaderBlob->data; shaderCodeSize = pShaderBlob->size;")
# DXC's half-precision variants use both Float16 and Int16 capabilities.
ffx_replace(backend "(bool)shaderFloat18Int8Features.shaderFloat16"
                    "shaderFloat18Int8Features.shaderFloat16 && physicalDeviceFeatures2.features.shaderInt16")
# Keep a host-visible device-local heap when unified memory has no other candidate.
ffx_replace(backend "if (requestedProperties == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT"
                    "if (bestCandidate != UINT32_MAX && requestedProperties == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT")
file(CONFIGURE OUTPUT "${ffx_backend}/ffx_vk.cpp" CONTENT "${backend}" @ONLY)

file(READ "${ffx_internal}/ffx_provider_fsr3upscale.cpp" provider)
# Use the portable unsigned 64-bit literal suffix for the provider ID.
ffx_replace(provider "ui64" "ull")
file(CONFIGURE OUTPUT "${ffx_effect}/ffx_provider_fsr3upscale.cpp" CONTENT "${provider}" @ONLY)
file(CONFIGURE OUTPUT "${ffx_host}/git_hash_branch.h" CONTENT "#pragma once\n" @ONLY)

add_library(larecomp_ffx_vk SHARED "${CMAKE_CURRENT_LIST_DIR}/ffx_linux.cpp"
    "${ffx_backend}/ffx_vk.cpp" "${ffx_effect}/ffx_provider_fsr3upscale.cpp"
    "${ffx_effect}/ffx_fsr3upscaler.cpp" "${ffx_effect}/ffx_fsr3upscaler_shaderblobs.cpp"
    "${ffx_host}/api/internal/ffx_assert.cpp" "${ffx_host}/api/internal/ffx_message.cpp"
    "${ffx_host}/api/internal/ffx_object_management.cpp")
target_include_directories(larecomp_ffx_vk PRIVATE "${ffx_host}" "${ffx_output}"
    "${ffx_backend}" "${ffx_effect}" "${LARECOMP_FFX_VULKAN_HEADERS}")
target_compile_features(larecomp_ffx_vk PRIVATE cxx_std_20)
target_compile_options(larecomp_ffx_vk PRIVATE "-D__declspec(x)=" -include "${CMAKE_CURRENT_LIST_DIR}/ffx_linux_port.h")
target_link_options(larecomp_ffx_vk PRIVATE LINKER:-z,defs)
target_link_libraries(larecomp_ffx_vk PRIVATE ${CMAKE_DL_LIBS})
set_target_properties(larecomp_ffx_vk PROPERTIES CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_dependencies(larecomp_ffx_vk larecomp_ffx_linux_shaders)
set(cases "")
foreach(row IN ITEMS "PREPARE_INPUTS prepare_inputs 0" "LUMA_PYRAMID luma_pyramid 0"
        "SHADING_CHANGE_PYRAMID shading_change_pyramid 0" "SHADING_CHANGE shading_change 1"
        "PREPARE_REACTIVITY prepare_reactivity 1" "LUMA_INSTABILITY luma_instability 0"
        "ACCUMULATE accumulate 1" "ACCUMULATE_SHARPEN accumulate 1" "RCAS rcas 0"
        "DEBUG_VIEW debug_view 0" "GENERATE_REACTIVE autogen_reactive 1")
    string(REGEX REPLACE "^([^ ]+) ([^ ]+) (.)$" "CHECK_FFX(\\1, ffx_fsr3upscaler_\\2_pass, \\3)\n" row "${row}")
    string(APPEND cases "${row}")
endforeach()
file(CONFIGURE OUTPUT "${ffx_output}/ffx_lookup_cases.h" CONTENT "${cases}" @ONLY)
file(CONFIGURE OUTPUT "${ffx_output}/lookup_check.cpp" CONTENT
    "#include \"${ffx_effect}/ffx_fsr3upscaler_shaderblobs.cpp\"\n#include \"${CMAKE_CURRENT_LIST_DIR}/ffx_lookup_check.inc\"\n" @ONLY)
add_executable(larecomp_ffx_lookup_check "${ffx_output}/lookup_check.cpp")
target_include_directories(larecomp_ffx_lookup_check PRIVATE "${ffx_output}")
target_compile_features(larecomp_ffx_lookup_check PRIVATE cxx_std_20)
target_compile_options(larecomp_ffx_lookup_check PRIVATE "-D__declspec(x)=")
add_dependencies(larecomp_ffx_lookup_check larecomp_ffx_linux_shaders)
add_custom_command(TARGET larecomp_ffx_lookup_check POST_BUILD COMMAND larecomp_ffx_lookup_check)
add_dependencies(larecomp_ffx_vk larecomp_ffx_lookup_check)
add_custom_command(TARGET larecomp_ffx_vk POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${ffx_vendor}/docs/license.md"
            "$<TARGET_FILE_DIR:larecomp_ffx_vk>/amd_fidelityfx_license.md" VERBATIM)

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
    if(NOT rel MATCHES "^(backend/vk/ffx_vk.cpp|api/internal/ffx_provider.h|.*/ffx_provider_fsr3(upscale|framegeneration).cpp|.*/ffx_frameinterpolation.cpp|.*/ffx_(fsr3upscaler|frameinterpolation|opticalflow).h)$")
        configure_file("${ffx_vendor}/${rel}" "${ffx_host}/${rel}" COPYONLY)
    endif()
endforeach()
set(ffx_backend "${ffx_host}/backend/vk")
set(ffx_effect "${ffx_host}/upscalers/fsr3/internal")
set(ffx_fg "${ffx_host}/framegeneration/fsr3/internal")
file(READ "${ffx_vendor}/api/internal/ffx_provider.h" provider_header)
# The Linux module supplies its own registry and does not link the SDK dispatcher.
string(FIND "${provider_header}" "ffxProvider* GetProvider(" registry)
if(registry EQUAL -1)
    message(FATAL_ERROR "FidelityFX: expected the SDK provider registry declaration")
endif()
string(SUBSTRING "${provider_header}" 0 "${registry}" provider_header)
file(CONFIGURE OUTPUT "${ffx_host}/api/internal/ffx_provider.h" CONTENT "${provider_header}" @ONLY)
# Linux wchar_t increases the size of AMD's internal resource records.
foreach(header IN ITEMS upscalers/fsr3/include/ffx_fsr3upscaler.h
        framegeneration/fsr3/include/ffx_frameinterpolation.h framegeneration/fsr3/include/ffx_opticalflow.h)
    file(READ "${ffx_vendor}/${header}" context_header)
    ffx_replace(context_header "(FFX_SDK_DEFAULT_CONTEXT_SIZE)" "(2 * FFX_SDK_DEFAULT_CONTEXT_SIZE)")
    file(CONFIGURE OUTPUT "${ffx_host}/${header}" CONTENT "${context_header}" @ONLY)
endforeach()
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
# RADV's uncached copies of its memory types come last, where the backend's search takes them.
# LARECOMP_FFX_MEMORY=cached leaves them out.
ffx_replace(backend "uint32_t bestCandidate = UINT32_MAX;"
                    "if (FfxLinuxPolicy(physicalDevice, FFX_VK(vkGetPhysicalDeviceProperties), FFX_VK(vkEnumerateDeviceExtensionProperties)).cached)\n        memRequirements.memoryTypeBits = FfxLinuxCachedMemoryTypes(memProperties, memRequirements.memoryTypeBits, requestedProperties);\n    uint32_t bestCandidate = UINT32_MAX;")
# Colour compression off for the images the backend makes, when a switch asks for it.
set(create "if (backendContext->vkFunctionTable.vkCreateImage(backendContext->device, &imageInfo,")
ffx_replace(backend "${create}"
                    "VkImageCompressionControlEXT compression{VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT};\n        compression.flags = VK_IMAGE_COMPRESSION_DISABLED_EXT;\n        if (FfxLinuxPolicy(backendContext->physicalDevice, FFX_VK(vkGetPhysicalDeviceProperties), FFX_VK(vkEnumerateDeviceExtensionProperties)).dcc_off)\n            imageInfo.pNext = &compression;\n        ${create}")
ffx_replace(backend "switch (gpuJob->jobType)"
                    "FfxLinuxFullBarrier(backendContext->vkFunctionTable.vkCmdPipelineBarrier, vkCommandBuffer);\n        switch (gpuJob->jobType)")
# LARECOMP_FFX_POOL=small sizes the descriptor pool by what one set can bind, not by the backend's
# whole resource table. The sets themselves are counted above it: FFX_MAX_PASS_COUNT pipelines per context, 40 sets each.
set(sets "backendContext->maxEffectContexts * FFX_MAX_RESOURCE_COUNT * FFX_MAX_PASS_COUNT")
# A set's buffers to read and to write share one descriptor type.
ffx_replace(backend "VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, ${sets}"
                    "VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, (FfxLinuxSwitch(\"LARECOMP_FFX_POOL\", \"small\") ? backendContext->maxEffectContexts * (FFX_MAX_NUM_SRVS + FFX_MAX_NUM_UAVS) * FFX_MAX_PASS_COUNT : ${sets})")
ffx_replace(backend "${sets} * FFX_MAX_QUEUED_FRAMES * MAX_PIPELINE_USAGE_PER_FRAME }"
                    "(FfxLinuxSwitch(\"LARECOMP_FFX_POOL\", \"small\") ? backendContext->maxEffectContexts * FFX_MAX_NUM_SRVS * FFX_MAX_PASS_COUNT : ${sets}) * FFX_MAX_QUEUED_FRAMES * MAX_PIPELINE_USAGE_PER_FRAME }")
file(CONFIGURE OUTPUT "${ffx_backend}/ffx_vk.cpp" CONTENT "${backend}" @ONLY)
# The patched search alone, for ffx_memory_types_check.cpp.
string(FIND "${backend}" "uint32_t findMemoryTypeIndex(" begin)
string(FIND "${backend}" "VkBufferUsageFlags ffxGetVKBufferUsageFlagsFromResourceUsage(" end REVERSE)
if(begin EQUAL -1 OR NOT end GREATER begin)
    message(FATAL_ERROR "FidelityFX: expected the backend's memory type search")
endif()
math(EXPR length "${end} - ${begin}")
string(SUBSTRING "${backend}" ${begin} ${length} search)
file(CONFIGURE OUTPUT "${ffx_output}/ffx_find_memory_type.inc" CONTENT "${search}" @ONLY)

# Use the portable unsigned 64-bit literal suffix for the provider ID.
foreach(path IN ITEMS upscalers/fsr3/internal/ffx_provider_fsr3upscale.cpp
        framegeneration/fsr3/internal/ffx_provider_fsr3framegeneration.cpp)
    file(READ "${ffx_vendor}/${path}" provider)
    ffx_replace(provider "ui64" "ull")
    if(path MATCHES "framegeneration.cpp$")
        # POSIX wide printf needs the explicit wide-string length modifier.
        ffx_replace(provider "L\"%s%d\"" "L\"%ls%d\"")
    endif()
    file(CONFIGURE OUTPUT "${ffx_host}/${path}" CONTENT "${provider}" @ONLY)
endforeach()
# Select the floating-point overload for the interpolation filter's CPU-side LUT.
file(READ "${ffx_vendor}/framegeneration/fsr3/internal/ffx_frameinterpolation.cpp" interpolation)
ffx_replace(interpolation "return abs(value)" "return std::abs(value)")
file(CONFIGURE OUTPUT "${ffx_fg}/ffx_frameinterpolation.cpp" CONTENT "${interpolation}" @ONLY)
file(CONFIGURE OUTPUT "${ffx_host}/git_hash_branch.h" CONTENT "#pragma once\n" @ONLY)

add_library(larecomp_ffx_vk SHARED "${CMAKE_CURRENT_LIST_DIR}/ffx_linux.cpp"
    "${ffx_backend}/ffx_vk.cpp" "${ffx_effect}/ffx_provider_fsr3upscale.cpp"
    "${ffx_effect}/ffx_fsr3upscaler.cpp" "${ffx_effect}/ffx_fsr3upscaler_shaderblobs.cpp"
    "${ffx_fg}/ffx_provider_fsr3framegeneration.cpp" "${ffx_fg}/ffx_frameinterpolation.cpp"
    "${ffx_fg}/ffx_frameinterpolation_shaderblobs.cpp" "${ffx_fg}/ffx_opticalflow.cpp"
    "${ffx_fg}/ffx_opticalflow_shaderblobs.cpp"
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
add_executable(larecomp_ffx_memory_types_check "${CMAKE_CURRENT_LIST_DIR}/ffx_memory_types_check.cpp")
target_include_directories(larecomp_ffx_memory_types_check PRIVATE "${CMAKE_CURRENT_LIST_DIR}"
    "${ffx_output}" "${LARECOMP_FFX_VULKAN_HEADERS}")
target_compile_features(larecomp_ffx_memory_types_check PRIVATE cxx_std_20)
add_custom_command(TARGET larecomp_ffx_memory_types_check POST_BUILD COMMAND larecomp_ffx_memory_types_check)
add_dependencies(larecomp_ffx_vk larecomp_ffx_memory_types_check)
function(larecomp_ffx_check_lookups effect dir accessor prefix key_count key_shift)
    set(target "larecomp_ffx_${effect}_lookup_check")
    set(cases "")
    foreach(row IN LISTS ARGN)
        string(REGEX REPLACE "^([^ ]+) ([^ ]+) (.)$" "CHECK_FFX(FFX_${prefix}_PASS_\\1, ffx_${effect}\\2, \\3)\n" row "${row}")
        string(APPEND cases "${row}")
    endforeach()
    file(CONFIGURE OUTPUT "${ffx_output}/${target}.cpp" CONTENT
"#include \"${dir}/ffx_${effect}_shaderblobs.cpp\"
#define FFX_LOOKUP ${accessor}
#define FFX_KEY_COUNT ${key_count}
#define FFX_KEY_SHIFT ${key_shift}
#define FFX_HALF_FLAG ${prefix}_SHADER_PERMUTATION_ALLOW_FP16
#define FFX_WAVE_FLAG ${prefix}_SHADER_PERMUTATION_FORCE_WAVE64
#define FFX_CASES \"${target}.h\"
#include \"${CMAKE_CURRENT_FUNCTION_LIST_DIR}/ffx_lookup_check.inc\"
" @ONLY)
    file(CONFIGURE OUTPUT "${ffx_output}/${target}.h" CONTENT "${cases}" @ONLY)
    add_executable(${target} "${ffx_output}/${target}.cpp")
    target_include_directories(${target} PRIVATE "${ffx_output}")
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_options(${target} PRIVATE "-D__declspec(x)=")
    add_dependencies(${target} larecomp_ffx_linux_shaders)
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${target})
    add_dependencies(larecomp_ffx_vk ${target})
endfunction()
larecomp_ffx_check_lookups(fsr3upscaler "${ffx_effect}" fsr3UpscalerGetPermutationBlobByIndex FSR3UPSCALER 64 0
    "PREPARE_INPUTS _prepare_inputs_pass 0" "LUMA_PYRAMID _luma_pyramid_pass 0"
    "SHADING_CHANGE_PYRAMID _shading_change_pyramid_pass 0" "SHADING_CHANGE _shading_change_pass 1"
    "PREPARE_REACTIVITY _prepare_reactivity_pass 1" "LUMA_INSTABILITY _luma_instability_pass 0"
    "ACCUMULATE _accumulate_pass 1" "ACCUMULATE_SHARPEN _accumulate_pass 1" "RCAS _rcas_pass 0"
    "DEBUG_VIEW _debug_view_pass 0" "GENERATE_REACTIVE _autogen_reactive_pass 1")
larecomp_ffx_check_lookups(opticalflow "${ffx_fg}" opticalflowGetPermutationBlobByIndex OPTICALFLOW 2 2
    "PREPARE_LUMA _prepare_luma_pass 0" "GENERATE_OPTICAL_FLOW_INPUT_PYRAMID _compute_luminance_pyramid_pass 0"
    "GENERATE_SCD_HISTOGRAM _generate_scd_histogram_pass 0" "COMPUTE_SCD_DIVERGENCE _compute_scd_divergence_pass 0"
    "COMPUTE_OPTICAL_FLOW_ADVANCED_V5 _compute_optical_flow_advanced_pass_v5 0"
    "FILTER_OPTICAL_FLOW_V5 _filter_optical_flow_pass_v5 0" "SCALE_OPTICAL_FLOW_ADVANCED_V5 _scale_optical_flow_advanced_pass_v5 0")
larecomp_ffx_check_lookups(frameinterpolation "${ffx_fg}" frameInterpolationGetPermutationBlobByIndex FRAMEINTERPOLATION 8 0
    "RECONSTRUCT_AND_DILATE _reconstruct_and_dilate_pass 0" "SETUP _setup_pass 0"
    "RECONSTRUCT_PREV_DEPTH _reconstruct_previous_depth_pass 0" "GAME_MOTION_VECTOR_FIELD _game_motion_vector_field_pass 0"
    "OPTICAL_FLOW_VECTOR_FIELD _optical_flow_vector_field_pass 0" "DISOCCLUSION_MASK _disocclusion_mask_pass 0"
    "INTERPOLATION _pass 0" "INPAINTING_PYRAMID _compute_inpainting_pyramid_pass 0" "INPAINTING _inpainting_pass 0"
    "GAME_VECTOR_FIELD_INPAINTING_PYRAMID _compute_game_vector_field_inpainting_pyramid_pass 0" "DEBUG_VIEW _debug_view_pass 0")
include("${CMAKE_CURRENT_LIST_DIR}/../InstallManifest.cmake")
larecomp_stage_copy(larecomp_ffx_vk amd_fidelityfx_license.md "${ffx_vendor}/docs/license.md" "")

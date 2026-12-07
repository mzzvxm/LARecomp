# Fetch the MIT-licensed analytical FidelityFX inputs into the build tree.
include("${CMAKE_CURRENT_LIST_DIR}/ReadDeps.cmake")

set(LARECOMP_FFX_LINUX_DIR "" CACHE PATH "An unpacked copy of the pinned FidelityFX SDK for Linux")
option(LARECOMP_FFX_LINUX_FETCH "Fetch the pinned FidelityFX source files for Linux" ON)

function(larecomp_fetch_fidelityfx_linux)
    string(JSON kit ERROR_VARIABLE pin_error GET "${LARECOMP_DEPS}" local_kits fidelityfx_linux)
    string(JSON version ERROR_VARIABLE version_error GET "${kit}" version)
    string(JSON url ERROR_VARIABLE url_error GET "${kit}" url)
    string(JSON count ERROR_VARIABLE files_error LENGTH "${kit}" files)
    if(pin_error OR version_error OR url_error OR files_error OR
       NOT version MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$" OR NOT url)
        message(WARNING "FidelityFX: missing or invalid Linux kit pins, building without FSR")
        return()
    endif()

    set(required
        api/include/ffx_api.h api/include/ffx_api.hpp
        api/include/ffx_api_types.h api/include/vk/ffx_api_vk.h
        api/internal/ffx_api_helper.h api/internal/ffx_backends.h
        api/internal/ffx_assert.cpp api/internal/ffx_assert.h
        api/internal/ffx_error.h api/internal/ffx_interface.h api/internal/ffx_internal_types.h
        api/internal/ffx_message.cpp api/internal/ffx_message.h
        api/internal/ffx_object_management.cpp api/internal/ffx_object_management.h
        api/internal/ffx_provider.h api/internal/ffx_util.h
        api/internal/gpu/ffx_common_types.h
        api/internal/gpu/ffx_core.h
        api/internal/gpu/ffx_core_cpu.h
        api/internal/gpu/ffx_core_gpu_common.h
        api/internal/gpu/ffx_core_gpu_common_half.h
        api/internal/gpu/ffx_core_hlsl.h
        api/internal/gpu/ffx_core_portability.h
        backend/vk/ffx_vk.cpp backend/vk/ffx_vk.h
        docs/license.md
        framegeneration/fsr3/include/ffx_frameinterpolation.h
        framegeneration/fsr3/include/ffx_opticalflow.h
        framegeneration/fsr3/include/ffx_provider_fsr3framegeneration.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_callbacks_hlsl.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_common.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_compute_game_vector_field_inpainting_pyramid.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_compute_inpainting_pyramid.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_debug_view.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_disocclusion_mask.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_game_motion_vector_field.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_inpainting.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_optical_flow_vector_field.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_reconstruct_dilated_velocity_and_previous_depth.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_reconstruct_previous_depth.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_resources.h
        framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_setup.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_callbacks_hlsl.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_common.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_compute_luminance_pyramid.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_compute_optical_flow_v5.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_compute_scd_divergence.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_filter_optical_flow_v5.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_generate_scd_histogram.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_prepare_luma.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_resources.h
        framegeneration/fsr3/include/gpu/opticalflow/ffx_opticalflow_scale_optical_flow_advanced_v5.h
        framegeneration/fsr3/include/gpu/spd/ffx_spd.h
        framegeneration/fsr3/internal/ffx_frameinterpolation.cpp
        framegeneration/fsr3/internal/ffx_frameinterpolation_private.h
        framegeneration/fsr3/internal/ffx_frameinterpolation_shaderblobs.cpp
        framegeneration/fsr3/internal/ffx_frameinterpolation_shaderblobs.h
        framegeneration/fsr3/internal/ffx_opticalflow.cpp
        framegeneration/fsr3/internal/ffx_opticalflow_private.h
        framegeneration/fsr3/internal/ffx_opticalflow_shaderblobs.cpp
        framegeneration/fsr3/internal/ffx_opticalflow_shaderblobs.h
        framegeneration/fsr3/internal/ffx_provider_fsr3framegeneration.cpp
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_compute_game_vector_field_inpainting_pyramid_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_compute_inpainting_pyramid_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_debug_view_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_disocclusion_mask_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_game_motion_vector_field_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_inpainting_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_optical_flow_vector_field_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_reconstruct_and_dilate_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_reconstruct_previous_depth_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_frameinterpolation_setup_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_opticalflow_compute_luminance_pyramid_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_opticalflow_compute_optical_flow_advanced_pass_v5.hlsl
        framegeneration/fsr3/internal/shaders/ffx_opticalflow_compute_scd_divergence_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_opticalflow_filter_optical_flow_pass_v5.hlsl
        framegeneration/fsr3/internal/shaders/ffx_opticalflow_generate_scd_histogram_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_opticalflow_prepare_luma_pass.hlsl
        framegeneration/fsr3/internal/shaders/ffx_opticalflow_scale_optical_flow_advanced_pass_v5.hlsl
        framegeneration/include/ffx_framegeneration.h
        framegeneration/include/ffx_framegeneration.hpp
        framegeneration/include/ffx_framegeneration_api_types.h
        framegeneration/internal/ffx_framegeneration_internal.h
        framegeneration/include/vk/ffx_api_framegeneration_vk.h
        upscalers/fsr3/include/ffx_fsr3upscaler.h
        upscalers/fsr3/include/ffx_provider_fsr3upscale.h
        upscalers/fsr3/include/gpu/fsr1/ffx_fsr1.h
        upscalers/fsr3/include/gpu/fsr2/ffx_fsr2_resources.h
        upscalers/fsr3/include/gpu/fsr3/ffx_fsr3_resources.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_accumulate.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_callbacks_hlsl.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_common.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_debug_view.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_luma_instability.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_luma_pyramid.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_prepare_inputs.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_prepare_reactivity.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_rcas.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_reproject.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_resources.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_sample.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_shading_change.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_shading_change_pyramid.h
        upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_upsample.h
        upscalers/fsr3/include/gpu/spd/ffx_spd.h
        upscalers/fsr3/internal/ffx_fsr3upscaler.cpp
        upscalers/fsr3/internal/ffx_fsr3upscaler_private.h
        upscalers/fsr3/internal/ffx_fsr3upscaler_shaderblobs.cpp
        upscalers/fsr3/internal/ffx_fsr3upscaler_shaderblobs.h
        upscalers/fsr3/internal/ffx_provider_fsr3upscale.cpp
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_accumulate_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_autogen_reactive_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_debug_view_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_luma_instability_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_luma_pyramid_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_prepare_inputs_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_prepare_reactivity_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_rcas_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_shading_change_pass.hlsl
        upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_shading_change_pyramid_pass.hlsl
        upscalers/include/ffx_upscale.h upscalers/include/ffx_upscale.hpp)
    list(LENGTH required required_count)
    if(NOT count EQUAL required_count)
        message(WARNING "FidelityFX: incomplete Linux file pins, building without FSR")
        return()
    endif()
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON path ERROR_VARIABLE path_error GET "${kit}" files ${i} path)
        string(JSON sha ERROR_VARIABLE sha_error GET "${kit}" files ${i} sha256)
        string(REGEX REPLACE "^Kits/FidelityFX/" "" relative "${path}")
        string(LENGTH "${sha}" sha_length)
        if(path_error OR sha_error OR NOT path STREQUAL "Kits/FidelityFX/${relative}" OR
           NOT relative IN_LIST required OR NOT sha_length EQUAL 64 OR NOT sha MATCHES "^[0-9a-f]+$")
            message(WARNING "FidelityFX: invalid Linux pin for ${path}, building without FSR")
            return()
        endif()
        list(REMOVE_ITEM required "${relative}")
        list(APPEND paths "${path}")
        set("sha_${path}" "${sha}")
    endforeach()

    set(root "${CMAKE_BINARY_DIR}/_deps/fidelityfx-linux-${version}")
    foreach(path IN LISTS paths)
        set(local "${root}/${path}")
        set(candidate "${local}.part")
        set(expected "${sha_${path}}")
        if(EXISTS "${candidate}" AND NOT IS_DIRECTORY "${candidate}")
            file(REMOVE "${candidate}")
        endif()
        if(LARECOMP_FFX_LINUX_DIR)
            set(input "${LARECOMP_FFX_LINUX_DIR}/${path}")
            if(NOT EXISTS "${input}" OR IS_DIRECTORY "${input}")
                message(WARNING "FidelityFX: local Linux kit has no ${path}, building without FSR")
                return()
            endif()
            file(SHA256 "${input}" actual)
            if(NOT actual STREQUAL expected)
                message(FATAL_ERROR "FidelityFX: ${input} does not match its SHA-256 (got ${actual}, expected ${expected})")
            endif()
        endif()
        if(IS_DIRECTORY "${local}")
            message(WARNING "FidelityFX: Linux kit path ${local} is a directory, building without FSR")
            return()
        elseif(EXISTS "${local}")
            file(SHA256 "${local}" actual)
            if(NOT actual STREQUAL expected)
                file(REMOVE "${local}")
                message(FATAL_ERROR "FidelityFX: ${local} does not match its SHA-256 (got ${actual}, expected ${expected})")
            endif()
            continue()
        endif()
        if(LARECOMP_FFX_LINUX_DIR)
            get_filename_component(parent "${local}" DIRECTORY)
            file(MAKE_DIRECTORY "${parent}")
            file(COPY_FILE "${input}" "${candidate}")
        elseif(LARECOMP_FFX_LINUX_FETCH)
            file(DOWNLOAD "${url}/${path}" "${candidate}" STATUS status TLS_VERIFY ON INACTIVITY_TIMEOUT 30)
            list(GET status 0 code)
            if(NOT code EQUAL 0)
                list(GET status 1 detail)
                file(REMOVE "${candidate}")
                message(WARNING "FidelityFX: could not fetch ${path} (${detail}), building without FSR")
                return()
            endif()
        else()
            message(STATUS "larecomp: FidelityFX Linux kit unavailable with fetch disabled, building without FSR")
            return()
        endif()
        file(SHA256 "${candidate}" actual)
        if(NOT actual STREQUAL expected)
            file(REMOVE "${candidate}")
            message(FATAL_ERROR "FidelityFX: ${path} does not match its SHA-256 (got ${actual}, expected ${expected})")
        endif()
        file(RENAME "${candidate}" "${local}")
    endforeach()

    set(dependencies "")
    foreach(path IN LISTS paths)
        list(APPEND dependencies "${root}/${path}")
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${dependencies})
    list(FILTER dependencies INCLUDE REGEX "\\.h$")
    set(LARECOMP_FFX_LINUX_KIT "${root}/Kits/FidelityFX" PARENT_SCOPE)
    set(LARECOMP_FFX_LINUX_SHADER_HEADERS "${dependencies}" PARENT_SCOPE)
    set(LARECOMP_FFX_LINUX_PINNED_FILES "${paths}" PARENT_SCOPE)
    message(STATUS "larecomp: FidelityFX SDK ${version} for Linux fetched and verified in ${root}")
endfunction()

set(LARECOMP_FFX_LINUX_KIT "")
set(LARECOMP_FFX_LINUX_SHADER_HEADERS "")
larecomp_fetch_fidelityfx_linux()

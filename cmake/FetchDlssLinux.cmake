# Fetch the Linux NGX files into the build tree. Enable DLSS only after verifying the entire kit.
include("${CMAKE_CURRENT_LIST_DIR}/ReadDeps.cmake")

function(larecomp_fetch_dlss_linux)
    string(JSON kit ERROR_VARIABLE pin_error GET "${LARECOMP_DEPS}" local_kits dlss_linux)
    string(JSON version ERROR_VARIABLE version_error GET "${kit}" version)
    string(JSON url ERROR_VARIABLE url_error GET "${kit}" url)
    string(JSON count ERROR_VARIABLE files_error LENGTH "${kit}" files)
    if(pin_error OR version_error OR url_error OR files_error OR NOT version OR NOT url)
        message(WARNING "DLSS (NGX): missing kit pins; building without DLSS")
        return()
    endif()

    set(lib "lib/Linux_x86_64/libnvsdk_ngx.a")
    set(runtime "lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.${version}")
    set(rr_runtime "lib/Linux_x86_64/rel/libnvidia-ngx-dlssd.so.${version}")
    # Include transitive headers, both runtimes and their licence.
    set(required
        include/nvsdk_ngx.h
        include/nvsdk_ngx_defs.h
        include/nvsdk_ngx_defs_dlssd.h
        include/nvsdk_ngx_defs_vk.h
        include/nvsdk_ngx_helpers.h
        include/nvsdk_ngx_helpers_cuda.h
        include/nvsdk_ngx_helpers_d3d.h
        include/nvsdk_ngx_helpers_dlssd_vk.h
        include/nvsdk_ngx_helpers_vk.h
        include/nvsdk_ngx_params.h
        include/nvsdk_ngx_params_dlssd.h
        include/nvsdk_ngx_vk.h
        "${lib}" "${runtime}" "${rr_runtime}" LICENSE.txt)
    list(LENGTH required required_count)
    if(NOT count EQUAL required_count)
        message(WARNING "DLSS (NGX): incomplete file pins; building without DLSS")
        return()
    endif()
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON path ERROR_VARIABLE path_error GET "${kit}" files ${i} path)
        string(JSON hash ERROR_VARIABLE hash_error GET "${kit}" files ${i} sha256)
        string(LENGTH "${hash}" hash_length)
        if(path_error OR hash_error OR NOT path IN_LIST required OR
           NOT hash_length EQUAL 64 OR NOT hash MATCHES "^[0-9a-f]+$")
            message(WARNING "DLSS (NGX): invalid pin for ${path}; building without DLSS")
            return()
        endif()
        list(REMOVE_ITEM required "${path}")
        list(APPEND paths "${path}")
        set("sha_${path}" "${hash}")
    endforeach()

    set(root "${CMAKE_BINARY_DIR}/_deps/dlss-linux-${version}")
    foreach(path IN LISTS paths)
        set(local "${root}/${path}")
        set(candidate "${local}.part")
        set(expected "${sha_${path}}")
        if(EXISTS "${local}")
            file(SHA256 "${local}" actual)
            if(actual STREQUAL expected)
                continue()
            endif()
            file(REMOVE "${local}")
        endif()

        file(DOWNLOAD "${url}/${path}" "${candidate}" STATUS status TLS_VERIFY ON INACTIVITY_TIMEOUT 30)
        list(GET status 0 code)
        if(NOT code EQUAL 0)
            list(GET status 1 detail)
            file(REMOVE "${candidate}")
            message(WARNING "DLSS (NGX): could not fetch ${path} (${detail}); building without DLSS")
            return()
        endif()
        file(SHA256 "${candidate}" actual)
        if(NOT actual STREQUAL expected)
            file(REMOVE "${candidate}")
            message(FATAL_ERROR "DLSS (NGX): ${path} does not match its SHA-256 (got ${actual}, expected ${expected})")
        endif()
        file(RENAME "${candidate}" "${local}")
    endforeach()

    set(LARECOMP_DLSS_LINUX_KIT "${root}" PARENT_SCOPE)
    set(LARECOMP_DLSS_LINUX_LIB "${root}/${lib}" PARENT_SCOPE)
    set(LARECOMP_DLSS_LINUX_RUNTIME "${root}/${runtime}" PARENT_SCOPE)
    set(LARECOMP_DLSS_LINUX_RR_RUNTIME "${root}/${rr_runtime}" PARENT_SCOPE)
    message(STATUS "larecomp: DLSS SDK ${version} for Linux fetched and verified in ${root}")
endfunction()

larecomp_fetch_dlss_linux()

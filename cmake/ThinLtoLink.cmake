include_guard(GLOBAL)

set(LARECOMP_LTO_CACHE_DIR "${CMAKE_BINARY_DIR}/lto-cache" CACHE PATH
    "Persistent ThinLTO backend cache")
file(MAKE_DIRECTORY "${LARECOMP_LTO_CACHE_DIR}")
if(APPLE)
    message(STATUS "larecomp: ThinLTO cache ${LARECOMP_LTO_CACHE_DIR}; Apple cache limit is 10% of free space")
else()
    message(STATUS "larecomp: ThinLTO cache ${LARECOMP_LTO_CACHE_DIR}; 2 GiB lld cache limit fits about nine full links at 215 MB each")
endif()

function(larecomp_thinlto_cache_options target scope)
    # Measured full links use about 215 MB each (711 entries), so 2 GiB fits about nine.
    if(APPLE)
        set(_options "LINKER:-cache_path_lto,${LARECOMP_LTO_CACHE_DIR}"
            "LINKER:-prune_interval_lto,1200" "LINKER:-prune_after_lto,604800"
            "LINKER:-max_relative_cache_size_lto,10")
    elseif(WIN32 AND NOT MINGW)
        if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            set(_prefix "")
        else()
            set(_prefix "LINKER:")
        endif()
        set(_options "${_prefix}/lldltocache:${LARECOMP_LTO_CACHE_DIR}"
            "${_prefix}/lldltocachepolicy:cache_size_bytes=2g:prune_after=604800s")
    else()
        set(_options "LINKER:--thinlto-cache-dir=${LARECOMP_LTO_CACHE_DIR}"
            "LINKER:--thinlto-cache-policy=cache_size_bytes=2g:prune_after=604800s")
    endif()
    foreach(_option IN LISTS _options)
        target_link_options(${target} ${scope} "$<$<CONFIG:Release,RelWithDebInfo>:${_option}>")
    endforeach()
endfunction()

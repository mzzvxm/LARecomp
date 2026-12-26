# Windows game builds fetch the pinned Intel SDK by default.
# Configure with -DLARECOMP_XESS_ZIP=<path to the official ZIP> for an offline build.
# Configure with -DLARECOMP_XESS_FETCH=OFF to build without the kit.
include("${CMAKE_CURRENT_LIST_DIR}/ReadDeps.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ReadXess.cmake")

# For files that are still wrong straight after unpacking them from a ZIP that passed its check.
function(_larecomp_xess_stop problem)
    message(FATAL_ERROR "XeSS: ${problem}\n"
        "The file was unpacked again from the checked download and is still not right. Something on this PC "
        "removes or changes it, often an antivirus. Look in its quarantine or history, allow the LARecomp "
        "install folder, then try again.")
endfunction()

function(larecomp_fetch_xess local_zip out)
    set(${out} "" PARENT_SCOPE)
    larecomp_read_kit(xess kit)
    larecomp_read_xess("${kit}" pins)
    string(JSON version GET "${kit}" version)
    string(JSON url GET "${kit}" url)
    string(JSON zip_sha GET "${kit}" zip_sha256)
    set(root "${CMAKE_BINARY_DIR}/_deps/xess-${version}-${zip_sha}")
    set(members "${root}/members")
    file(MAKE_DIRECTORY "${root}")
    # The download is bounded by inactivity, so a waiter can share the result
    # even when the transfer takes a long time.
    file(LOCK "${root}/.lock" GUARD FUNCTION RESULT_VARIABLE locked)
    if(NOT locked STREQUAL "0")
        message(FATAL_ERROR "XeSS: could not lock ${root} (${locked})")
    endif()

    if(local_zip)
        get_filename_component(zip "${local_zip}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        # An explicit input must be checked even when the extracted kit is already cached.
        larecomp_verify_xess_file("${zip}" "${zip_sha}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${zip}")
    else()
        set(zip "${root}/XeSS_SDK_${version}.zip")
        if(NOT EXISTS "${zip}")
            message(STATUS "XeSS: fetching ${url}")
            file(DOWNLOAD "${url}" "${zip}.part" TLS_VERIFY ON INACTIVITY_TIMEOUT 120 STATUS status)
            list(GET status 0 code)
            if(NOT code EQUAL 0)
                list(GET status 1 reason)
                file(REMOVE "${zip}.part")
                message(WARNING "XeSS: could not fetch ${url} (${reason}); building without XeSS. "
                    "Set LARECOMP_XESS_ZIP to use the official archive offline.")
                return()
            endif()
            larecomp_verify_xess_file("${zip}.part" "${zip_sha}")
            file(RENAME "${zip}.part" "${zip}")
        else()
            larecomp_verify_xess_file("${zip}" "${zip_sha}")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${zip}")
    endif()

    # An earlier unpacking that no longer matches is thrown away once. A link is left for the check below to refuse.
    if(EXISTS "${members}" AND NOT IS_SYMLINK "${members}")
        larecomp_check_xess_members("${members}" "${pins}" problem ${pins_paths})
        if(problem)
            message(STATUS "XeSS: unpacking the SDK again (${problem})")
            file(REMOVE_RECURSE "${members}")
            if(EXISTS "${members}")
                message(FATAL_ERROR "XeSS: ${problem}\n"
                    "The folder ${members} could not be removed to unpack the SDK again. Delete it, then try again.")
            endif()
        endif()
    endif()

    if(NOT EXISTS "${members}")
        string(RANDOM LENGTH 12 ALPHABET "0123456789abcdef" nonce)
        set(scratch "${root}/extract-${nonce}")
        file(MAKE_DIRECTORY "${scratch}")
        # TOUCH: the archive's dates are not restored (see FetchDxcHost.cmake).
        file(ARCHIVE_EXTRACT INPUT "${zip}" DESTINATION "${scratch}" TOUCH PATTERNS ${pins_paths})
        larecomp_check_xess_members("${scratch}" "${pins}" problem ${pins_paths})
        if(problem)
            _larecomp_xess_stop("${problem}")
        endif()
        file(RENAME "${scratch}" "${members}")
    endif()
    larecomp_check_xess_members("${members}" "${pins}" problem ${pins_paths})
    if(problem)
        _larecomp_xess_stop("${problem}")
    endif()

    foreach(path IN LISTS pins_paths)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${members}/${path}")
    endforeach()
    foreach(group sr low_latency frame_generation)
        set(${out}_${group}_version "${pins_${group}_version}" PARENT_SCOPE)
        set(${out}_${group}_sha256 "${pins_${group}_sha256}" PARENT_SCOPE)
    endforeach()
    set(${out} "${members}" PARENT_SCOPE)
    message(STATUS "XeSS: SDK ${version} archive and all selected members verified")
endfunction()

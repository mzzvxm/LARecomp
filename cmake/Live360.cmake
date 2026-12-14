# Compile live360 imports directly into the game so they win over the SDK's dynamic providers.
find_package(Git REQUIRED)
set(_rx "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/rexliveless")
if(NOT EXISTS "${_rx}/src/net.cpp")
    message(FATAL_ERROR "Initialize thirdparty/rexliveless with git submodule update --init --recursive")
endif()

# Adapt the pinned imports in the build tree, leaving the submodule untouched.
set(_rx_build "${CMAKE_CURRENT_BINARY_DIR}/live360")
set(_rx_patch "${CMAKE_CURRENT_LIST_DIR}/rexliveless.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_rx_patch}")
# A checkout may move between Windows and WSL. Normalize both inputs before git apply.
configure_file("${_rx_patch}" "${_rx_build}/imports.patch" @ONLY NEWLINE_STYLE UNIX)
set(_rx_imports net.cpp live_sessions.cpp xam_live.cpp)
foreach(_file IN LISTS _rx_imports)
    configure_file("${_rx}/src/${_file}" "${_rx_build}/stage/${_file}" @ONLY NEWLINE_STYLE UNIX)
endforeach()
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${_rx_build}"
            "${GIT_EXECUTABLE}" -c core.autocrlf=false apply --no-index --whitespace=nowarn "${_rx_build}/imports.patch"
    WORKING_DIRECTORY "${_rx_build}/stage"
    COMMAND_ERROR_IS_FATAL ANY)
set(_rx_sources "${_rx}/src/guest.cpp" "${_rx}/src/enumerator.cpp"
                src/mc_engine/online/identity/xb_multiplayer.cpp)
foreach(_file IN LISTS _rx_imports)
    configure_file("${_rx_build}/stage/${_file}" "${_rx_build}/${_file}" COPYONLY)
    list(APPEND _rx_sources "${_rx_build}/${_file}")
endforeach()
set_property(SOURCE ${_rx_sources} APPEND PROPERTY INCLUDE_DIRECTORIES
             "${_rx}/src" "${_rx}/third_party" "${_rx}/include")
target_sources(larecomp PRIVATE ${_rx_sources})
if(WIN32)
    target_link_libraries(larecomp PRIVATE ws2_32 iphlpapi psapi)
else()
    target_link_libraries(larecomp PRIVATE ${CMAKE_DL_LIBS})
endif()

# What a configure does when the pinned DXC release (cmake/deps.json) cannot be got. The shader compiler
# of a player's build is that release: the older compiler in thirdparty/dxc-bin (v1.8.2407) has compiler
# crashes and miscompiles the release fixed, and a player who is offline for a moment would never see a
# warning. So a failed fetch stops the configure and says how to try again. A developer who wants the
# bundled compiler on purpose turns LARECOMP_DXC_ALLOW_BUNDLED on.
#
# The same goes for a compiler the configure was told to use and that is not there: a
# LARECOMP_DXC_HOST_ARCHIVE or LARECOMP_DXC_LINUX_ARCHIVE that is not a file, a LARECOMP_DXC_HOST_DIR or
# LARECOMP_DXC_LINUX_DIR that is not a folder holding the compiler. An empty value is no request at all:
# the release is downloaded, as the launcher asks for when its own download failed.
#
# Used by FetchDxcHost.cmake (the Windows zip) and FetchDxcLinux.cmake (the Linux archive).
include_guard(GLOBAL)

option(LARECOMP_DXC_ALLOW_BUNDLED
       "Developers only: build with the older dxc of thirdparty/dxc-bin when the pinned DXC release cannot be fetched" OFF)

# version: the pinned release ("1.10.2611"), url: where it is downloaded from, reason: what failed.
function(larecomp_dxc_fetch_failed version url reason)
    if(LARECOMP_DXC_ALLOW_BUNDLED)
        message(WARNING "DXC: could not download ${version} from ${url} (${reason}). "
                        "LARECOMP_DXC_ALLOW_BUNDLED is ON, so the older dxc of thirdparty/dxc-bin (v1.8.2407) is used.")
    else()
        message(FATAL_ERROR "DXC: could not download the shader compiler ${version} from ${url} (${reason}).\n"
                            "The build stops here instead of using the older dxc of thirdparty/dxc-bin (v1.8.2407), "
                            "which has compiler crashes and miscompiles that ${version} fixes. "
                            "Check the internet connection and run the build again.\n"
                            "Developers only: -DLARECOMP_DXC_ALLOW_BUNDLED=ON builds with the older dxc on purpose.")
    endif()
endfunction()

# setting: the cache variable the configure was given ("LARECOMP_DXC_HOST_ARCHIVE"), path: its value,
# why: what is wrong with it ("does not exist").
function(larecomp_dxc_named_unusable setting path why)
    if(LARECOMP_DXC_ALLOW_BUNDLED)
        message(WARNING "DXC: ${setting}=${path} ${why}. "
                        "LARECOMP_DXC_ALLOW_BUNDLED is ON, so the older dxc of thirdparty/dxc-bin (v1.8.2407) is used.")
    else()
        message(FATAL_ERROR "DXC: ${setting}=${path} ${why}.\n"
                            "The build stops here instead of using the older dxc of thirdparty/dxc-bin (v1.8.2407), "
                            "which has compiler crashes and miscompiles that the pinned release fixes. "
                            "Correct the path, or set ${setting} empty to download the release.\n"
                            "Developers only: -DLARECOMP_DXC_ALLOW_BUNDLED=ON builds with the older dxc on purpose.")
    endif()
endfunction()

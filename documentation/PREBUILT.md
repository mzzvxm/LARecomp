# Prebuilt host code

Prebuilt host code is available for the native Windows and Linux x86-64 Release builds. Use `baseline` for the default CPU target or `x86-64-v3` for compatible CPUs, including Steam Deck. The same CPU level must be used for the package and for the translated game code.

To produce a package from a clean checkout, initialise the recursive submodules and run `python -B tools/prebuilt/build.py --platform <windows|linux> --cpu <baseline|x86-64-v3> --work <output>`. Use `--jobs` to set the compile count. Set `ImageOS` and `ImageVersion` to identify the build host. On Linux, install Brotli and make `libxml2.so.2` available to the kit's host tools. The script uses the pinned toolchain, SDK and offline DXC. The `LARECOMP_PUBLIC_ARCHIVE_ONLY` CMake option builds the `larecomp_public_archive` target. It needs no game or vendor kit.

Unpack a package into a separate directory. Configure the player build at the same game commit with `-DLARECOMP_PUBLIC_ARCHIVE=<absolute path>/larecomp-public.a`. Keep `manifest.json` and `LICENSES/` beside the archive. Use the pinned toolchain and the preset's C and C++ flags. CMake checks the format, OS, game and SDK commits, toolchain, CPU level, feature defines, archive size and SHA-256. It stages the notices under `LICENSES/prebuilt/` in the install.

The player still builds translated game code, the CPU guard, the Windows resources and the vendor adapters. When a vendor kit is absent the player build provides the unavailable implementation. `larecomp` links all archive members so their static registrations still run. To return to a full source build in an existing build directory, configure again with `-DLARECOMP_PUBLIC_ARCHIVE=`. The empty value clears the cached archive path.

The prebuilt workflow runs on `main`, `ci-test/**` and manual dispatch. Each build runs the package scripts' tests, checks every archive member and its inputs, scans for embedded machine paths, and packages the archive with its licences. The `ci-test/**` runs keep their results in the job log. On `main`, the four packages go into the commit's `code-<commit12>` draft release.

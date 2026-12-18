# Prebuilt host code

Prebuilt host code is available for the native Windows and Linux x86-64 Release builds. Use `baseline` for the default CPU target or `x86-64-v3` for compatible CPUs, including Steam Deck. The translated game code can use a different target through `LARECOMP_TRANSLATED_CPU`; `same` follows the package level, while `native` uses the build PC's features. The game checks both requirements at startup.

To produce a package from a clean checkout, initialise the recursive submodules and run `python -B tools/prebuilt/build.py --platform <windows|linux> --cpu <baseline|x86-64-v3> --work <output>`. Use `--jobs` to set the compile count. Set `ImageOS` and `ImageVersion` to identify the build host. On Linux, install Brotli and make `libxml2.so.2` available to the kit's host tools. The script uses the pinned toolchain, SDK and offline DXC. The `LARECOMP_PUBLIC_ARCHIVE_ONLY` CMake option builds the `larecomp_public_archive` target. It needs no game or vendor kit.

Unpack a package into a separate directory. Configure the player build at the same game commit with `-DLARECOMP_PUBLIC_ARCHIVE=<absolute path>/larecomp-public.a`. Keep `manifest.json` and `LICENSES/` beside the archive. Use the pinned toolchain and the preset's C and C++ flags. CMake checks the format, OS, game and SDK commits, toolchain, CPU level, feature defines, archive size and SHA-256. It stages the notices under `LICENSES/prebuilt/` in the install.

The player still builds translated game code, the CPU guard, the Windows resources and the vendor adapters. When a vendor kit is absent the player build provides the unavailable implementation. `larecomp` links all archive members so their static registrations still run. To return to a full source build in an existing build directory, configure again with `-DLARECOMP_PUBLIC_ARCHIVE=`. The empty value clears the cached archive path.

The prebuilt workflow runs on `main`, `ci-test/**` and manual dispatch. Each build runs the package scripts' tests, checks every archive member and its inputs, scans for embedded machine paths, and packages the archive with its licences. The `ci-test/**` runs keep their results in the job log.

On `main`, the four packages go into a draft pre-release in `mzzvxm/LAR-RXSDK`, named `Prebuilt code <commit12>` and tagged `code-<commit12>`. Its tag targets the pinned SDK commit and its release notes identify the LARecomp commit. The workflow uses the `PREBUILT_RELEASE_TOKEN` repository secret, and a temporary token may stand in. `PREBUILT_RELEASE_REPO` overrides the CI destination. The launcher reads packages only from `mzzvxm/LAR-RXSDK`. Without a release token or destination, the build still verifies the packages and skips publication.

The build jobs transfer the packages as workflow artifacts with one-day retention. A separate job downloads the files and uploads them to the draft from a fresh checkout.

After all four uploads pass, the index job verifies the release asset digests and uploads `code-prebuilt-<commit12>.json` last. By default, releases stay in draft. Set the repository variable `PUBLISH_PREBUILT_CODE` to `true` to publish after the index upload. Published packages are pre-releases and leave the Latest release unchanged.

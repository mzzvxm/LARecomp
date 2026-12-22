# LARecomp

> [!CAUTION]
> LARecomp's code is not free to take. It is licensed under GPL-3.0-only with additional terms: if you use any of it in your own recomp, your whole project must be released under the same licence with its source published, and LARecomp must be credited. Copying it into private or uncredited projects is a licence violation. See [License](#license).
> Contributions to the repository are welcome.

A static recompilation of **Midnight Club: Los Angeles (Complete Edition)** for Windows and Linux (x86-64) and the Mac (Apple silicon), built on the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk).

The launcher turns your own Xbox 360 copy into a game that runs directly on your computer. LARecomp's renderer uses Direct3D 12 or Vulkan on Windows, Vulkan on Linux and Metal on Mac through [Plume](https://github.com/mzzvxm/plume).

You supply the game data. Nothing from the disc is included here. [How to dump your own disc](https://github.com/mzzvxm/LARecomp/wiki/Dumping-Your-Game).

---

## Install and play

[Download the launcher](https://github.com/mzzvxm/LARecomp/releases) from the latest stable release. Open **Assets** and pick the file for your system. The launcher is unsigned. Only continue past a warning if you trust the download.

| System | File and first start |
|---|---|
| Windows | Open `LARecompLauncher.exe`. If SmartScreen warns you, choose **More info** then **Run anyway** if offered. Smart App Control has no one-time exception. |
| Linux and Steam Deck | Download the file ending in `-x86_64.AppImage`. In its properties, allow it to run as a program, then open it. Steam Deck hardware is unverified. |
| Mac (Apple silicon, macOS 26 or later) | Unzip `LARecomp-Launcher-macOS-arm64.zip` and open **LARecomp Launcher**. If macOS cannot verify the developer, go to **System Settings > Privacy & Security > Open Anyway** and confirm. |

1. Select **Start**. Use **Choose the disc image** for your Xbox 360 Complete Edition `.iso` (USA and Europe), or **Choose a folder** for the extracted files. Pick the folder containing `default.xex`.
2. Select **Next**, choose an install folder and check the space shown. Allow about 6 GB, plus room for the game files. Select **Next**.
3. Choose **Stable**, then **Next** and **Install**. Stay connected while the launcher downloads what it needs and builds the game on your computer. On Mac, install Apple's Command Line Tools if prompted.
4. Select **Play**. The game finishes any graphics preparation left over from setup. In the game, choose **+ NEW PROFILE**, enter a name and select **PLAY**. If the game finds a Xenia or RPCS3 save, you can import it or start fresh.

See [Getting Started](https://github.com/mzzvxm/LARecomp/wiki/Getting-Started) for the full steps and [Troubleshooting](https://github.com/mzzvxm/LARecomp/wiki/Troubleshooting) if setup stops.

---

## What you get

**One window for online play and mods.** Press **F6** to open **LARECOMP ONLINE**. On a Mac, hold **Fn** or **Globe** with **F6** if needed. With a controller, choose **SERVER BROWSER** or **FRIENDS** under **SYSTEM LINK** or **XBOX LIVE**. Use the shoulder buttons to switch between **Servers**, **Friends**, **My profile** and **Mods**. Add a friend with their code or from **Recent**. Rooms hold up to 31 players, or 16 on servers that accept online version 1. A race takes up to 16.

**Your car and camera.** In the paint shop, open **CARBON FIBER** to choose a finish for each group of parts. The choices stay with that car. Motorcycles have one choice for the tail, tank and cowl together. Under **SETTINGS > GAMEPLAY > CAMERA**, adjust the chase camera or move your seat in the cockpit. Each view has its own **FOV** setting.

The game boots to the menu, free roam and races work, and saves load. On top of that:

**Its own renderer.** It adds HDR, ambient occlusion, upscalers (FSR, DLSS), frame generation, ray traced effects and texture mods; what is offered depends on the graphics card. The old Xenia GPU emulation is kept as a hidden compatibility renderer for PCs where the native one will not start ([documentation/RUNNING.md](documentation/RUNNING.md#pause-menu)).

**Runs properly above 30 FPS.** The original code locks the simulation to a fixed 30 Hz timestep, and the well-known Xenia unlock makes the game run at double speed. LARecomp feeds the simulation the real measured frame time instead, so physics, camera and traffic behave the same at 30, 60, 120 and 144 FPS.

**Smooth frame pacing.** Frame times used to land on a 15.625 ms grid, which is Windows' default timer resolution rather than anything about the display. Raising timer resolution and taking presentation off vsync removed it and gained about 30% throughput.

**Camera and suspension that do not break at high frame rates.** Chase camera lag, chassis roll and the ground depth filter step with continuous-time exponential decay calibrated against the 30 FPS console curve, so they behave identically at any frame rate.

**Ultrawide and tall windows.** A 21:9 or 32:9 window gets a wider view instead of black bars (the vertical field of view stays the game's), and a taller one (16:10 such as 1920x1200 or the Steam Deck's 1280x800, 4:3, 5:4, even a portrait window) shows more above and below instead (the width of the view stays the game's), with the HUD at 16:9 in the middle either way. HUD WIDTH (pause menu, INTERFACE > UI; `hud_width`, applies at once) moves the HUD's corner pieces (minimap, speedometer, race position, lap and time, the phone) out toward the screen edges (the sides of a wide picture, the top and bottom of a tall one): CENTERED (the default) keeps them in the middle, WIDER moves them halfway, FULL puts each as far from its edge as on a 16:9 screen. The file takes any number from 0 to 100 (50 and 100 are WIDER and FULL). ASPECT RATIO (pause menu, DISPLAY; `aspect_ratio`, applies at once) is AUTO by default, the window's own shape; 16:9, 16:10, 21:9 and 32:9 keep that shape whatever the window is and leave pure black bars where the window is not that shape (21:9 on a 16:9 monitor has bars above and below, 16:9 on an ultrawide one at the sides). The Xenia renderer keeps 16:9 with bars in a window taller than that.

**A settings menu inside the game.** Press Start or Escape and open the SETTINGS tab: RECOMP SETTINGS, GRAPHICS, GAMEPLAY, CONTROLLER, INTERFACE and EXTRAS ([documentation/RUNNING.md](documentation/RUNNING.md#pause-menu) lists what each holds). Changes apply immediately and save when you leave the submenu.

**Quality of life.** An ISO install wizard if game files are missing, save import from Xenia and RPCS3, custom MP3 radio, Discord Rich Presence, a mod loader, a speedometer that switches between mph and km/h, and a language picker for the five translations on the disc: English, Spanish, French, German and Italian (Portuguese too, once a mod supplies its text).

---

## Building from source for contributors

### You need

- The ReXGlue SDK from [LAR-RXSDK](https://github.com/mzzvxm/LAR-RXSDK), branch `LARecomp` (version 0.15.0). Use the fork, not an official ReXGlue release: up to 0.14.0, their code generator refuses some of LARecomp's hooks (for example, hooks that read the stack pointer `r1`), which the fork supports.
- CMake 3.25 or newer
- Clang 23.1.7 on Windows or Linux. MSVC will not build this. On Apple silicon, use Apple Clang 17 or newer with the macOS 26 SDK or newer.
- Ninja
- Your own copy of the game, [dumped from your disc](https://github.com/mzzvxm/LARecomp/wiki/Dumping-Your-Game)

### Game data

Point LARecomp at a folder holding `default.xex` and the `xarchive_*.rpf` archives:

```
MCLA_Game_Files/
  default.xex
  xarchive_cache.rpf
  xarchive_audio.rpf
  ...
```

It looks for that folder on its own, in this order:

1. `--game_data_root` on the command line
2. The `MCLA_GAME_DATA` environment variable
3. The folder remembered from an earlier ISO install
4. Walking up from the executable, checking `MCLA_Game_Files/`, `game/`, `assets/` and the directory itself at each level

A directory only counts if it has `default.xex` **and** at least one of `xarchive_cache.rpf`, `xarchive_audio.rpf` or `xarchive_audlo.rpf` next to it. The startup check requires all three archives. If game files are missing or incomplete, the ISO install wizard offers to set them up.

For code generation, copy your disc's `default.xex` to `out/build/win-amd64-release/assets/default.xex` under the repository root. Create the folders if needed. This is the input path in `larecomp_manifest.toml` even when you build a different preset. Keep the full game folder for play.

### Build

The example below uses Windows. The release presets for Linux and Mac are `linux-amd64-release` and `mac-arm64-release`.

Point CMake at the SDK with `-DCMAKE_PREFIX_PATH=<sdk-install>` (an installed SDK) or `-DREXSDK_DIR=<LAR-RXSDK checkout>` (builds the SDK with the project). `generated/` is not in the repository, so run codegen before the first configure:

```powershell
git submodule update --init --recursive
<sdk-install>\bin\rexglue.exe codegen larecomp_manifest.toml
cmake --preset win-amd64-relwithdebinfo -DCMAKE_PREFIX_PATH=<sdk-install>
cmake --build out/build/win-amd64-relwithdebinfo
```

The executable lands in `out/build/win-amd64-relwithdebinfo/larecomp.exe`.

`LARECOMP_CPU_LEVEL` selects the host code and prebuilt package level: `baseline` (the default,
compatible with x86-64-v2), `x86-64-v3`, or `x86-64-v4`. `LARECOMP_TRANSLATED_CPU` selects the
translated game code separately. Its default, `same`, uses the package level; `native` asks Clang
for the build PC's CPU and features. A build for another PC can use the explicit form
`CPU:+feature,-feature,...`, with the complete signed feature list from Clang's native target
probe. The game checks the required CPU and operating system features at startup. It reads CPUID on
the starting thread because x86 hybrid processors expose the same usable instruction features across
their cores; use Repair to
rebuild after moving an installation to an incompatible PC. Native and explicit targets require
Clang or clang-cl. The native target explicitly disables `xsaves`, `shstk`, `uintr`, `enqcmd`,
`sgx`, `kl`, `widekl`, `pconfig`, `invpcid`, `wbnoinvd`, `hreset`, `rdpru`, `usermsr`,
`waitpkg`, `lwp`, `fsgsbase`, `ptwrite` and every `amx-*` feature: these instructions need
privileged execution, operating-system setup beyond the startup guard, or a check stricter than
Clang's native probe. The same filter applies to an explicit target. Reported features record the disabled values, and
explicit disable flags cover the entire list even when the compiler omits a feature from its answer.
If Clang reports a feature the startup guard cannot check, the resolver disables that feature and
keeps the other native features. The configure output names each feature disabled for this reason;
the game log and `machine.json` record the resulting target.

The build ID records the channel, eight-digit Git commit, and UTC configure date. CMake adds `+dirty` when it configures a modified checkout. Reconfigure after an unstaged edit to update that marker. The channel defaults to `DEV`. Set `-DLARECOMP_BUILD_CHANNEL=PREVIEW` for a preview or `-DLARECOMP_RELEASE_VERSION=1.0.0` for a `v1.0.0` release. Set `SOURCE_DATE_EPOCH` to reproduce the date. When Git HEAD is unavailable, `-DLARECOMP_BUILD_COMMIT=<full-hash>` identifies a source archive.

In Visual Studio, open the repo folder, pick **Windows AMD64 RelWithDebInfo**, and run.

### Play on Windows

```powershell
cd out\build\win-amd64-relwithdebinfo
$env:REX_LOG_LEVEL="warn"; Start-Process larecomp.exe
```

**Set `REX_LOG_LEVEL=warn`.** Non-Release builds log at `trace`, which is roughly 7,500 lines and 1.4 MB of synchronous disk writes per second during gameplay. That is enough to cause stutter on its own.

Everything else is in the pause menu. It defaults to 60 FPS with real frame delta on and vsync off.

The first start builds any missing shaders from your game files. A progress window appears while it works. The shaders go in `cache\shaders` next to the executable and are built again only when the game files, the shader compiler or LARecomp's builder change. The Xenia backend does not need them. `larecomp.exe --build_shader_packs` builds them without starting the game (no window; progress on the console, exit code 0 when they are in place): an installer can run it so the first start has nothing to build. After it, `larecomp.exe --precache_pipelines` does the pipelines the game would otherwise compile while the title starts, for your saved MSAA and upscaler choice: it fills your graphics driver's own cache for the game's API (add `--precache_pipelines_backend=vulkan` or `d3d12` for the other one) and, when nothing changed since (same driver, graphics card, settings and files), finishes in about a second.

**Ray traced shadows** (RT SHADOWS, LIGHTING AND SHADOWS; a graphics card with ray queries, on by itself on a fast one) trace the sun's shadows from the city's own triangles, which are built from your game files as well: about 250 MB in `cache\shaders\city`, a few seconds of work once, started by the game in the background the first time they are wanted. `larecomp.exe --build_city_pack` builds it ahead (no window, progress on the console, exit code 0 when it is in place); an installer can run it after `--build_shader_packs`.

### Linux and the Steam Deck

LARecomp uses Vulkan on Linux. The launcher's Linux build kit brings its own C++ library (libc++). A build made with the system's compiler (by hand, or by the launcher where its kit cannot start) links the system's libstdc++ instead, and that must be **version 13 or newer**. These have it:

- SteamOS 3.5 or newer (the Steam Deck)
- Ubuntu 24.04 or newer
- Fedora 39 or newer
- Arch Linux, kept up to date (and distributions based on it)

Older ones, such as Ubuntu 22.04 and Debian 12, do not. A build that links the system's library then refuses to start and the terminal says something like:

```
./larecomp: /lib/x86_64-linux-gnu/libstdc++.so.6: version `GLIBCXX_3.4.31' not found (required by ./larecomp)
```

The GLIBCXX number in that line can differ. Update the system to a version in the list above, or use a newer distribution.
<!-- CHECK: the exact GLIBCXX number was not read from a Linux binary (none on this PC); on a Linux build, `objdump -T larecomp | grep -o 'GLIBCXX_[0-9.]*' | sort -V | tail -1` gives it. -->

LARecomp needs no GTK. Where it asks for a file (the ISO of the first-run setup, a save to import) it opens the system's file chooser (the desktop portal, or zenity) and, on a system that has neither, shows a box to type the path in.

#### DLSS on Linux

On Linux, LARecomp uses NVIDIA NGX with Vulkan for DLSS Super Resolution, DLAA and DLSS Ray Reconstruction. It requires an RTX card with NVIDIA's proprietary driver. Vulkan also supports NVIDIA Reflex and AMD Anti-Lag 2 when the driver provides the corresponding feature. DLSS Frame Generation is available on Windows.

CMake fetches and verifies the pinned NVIDIA DLSS SDK during configuration. The build copies the Super Resolution and Ray Reconstruction runtimes and their licence next to `larecomp`. Without a network connection or a verified copy in the build folder, CMake builds without DLSS.

In the pause menu, choose DLSS under Upscaling. To use DLAA, choose it as the DLSS mode. The DLSS Ray Reconstruction row is available when DLSS and a compatible reflection or ray-tracing effect are active. The game log reports `[gpu] dlss (ngx): NGX started on '...'` when the backend starts.

---

## Documentation

The [wiki](https://github.com/mzzvxm/LARecomp/wiki) has the rest:

- [Dumping your game](https://github.com/mzzvxm/LARecomp/wiki/Dumping-Your-Game): getting the game files from your own disc
- [Getting started](https://github.com/mzzvxm/LARecomp/wiki/Getting-Started): first launch, and where settings and logs live
- [Settings reference](https://github.com/mzzvxm/LARecomp/wiki/Settings-Reference): every setting, environment variable and menu row
- [Working on the code](https://github.com/mzzvxm/LARecomp/wiki/Working-on-the-Code): hooks, codegen and the source layout
- [Troubleshooting](https://github.com/mzzvxm/LARecomp/wiki/Troubleshooting)

---

## Credits & Acknowledgments

**[mzzvxm](https://github.com/mzzvxm)**, author and maintainer of **[LARecomp](https://github.com/mzzvxm/larecomp)**, the original static recompilation of Midnight Club: Los Angeles, in development since 2025. This repository is the LARecomp project: the ReXGlue port, the in-game pause menu and settings system, the ISO install wizard, save porting from Xenia and RPCS3, custom music, Discord Rich Presence, the mod loader, and the bulk of the engine hook work.

Also the custom ReXGlue build LARecomp is developed against, published as [LAR-RXSDK](https://github.com/mzzvxm/LAR-RXSDK). Its rendering fixes are what removed the broken car body reflections and the intermittent HUD glitches.

**[BadassBaboon](https://github.com/BadassBaboon)** and the **[midnightclub fork](https://github.com/BadassBaboon/midnightclub)**.

Frame timing and high-frame-rate work, developed in the fork and carried into LARecomp:

- Real frame delta injection. The 2x speed bug needed hooks on **two** fixed-timestep paths, not the one the Xenia patch addresses, and it had to keep the timer reset guard that the Xenia patch skips. Dropping that guard caused a loud audio blowout.
- Frame pacing. Identifying the 15.625 ms grid as Windows timer granularity, and establishing that both `timeBeginPeriod(1)` and vsync off are required.
- The wall-clock frame limiter, deliberately not vblank-based so pacing stays continuous.
- Continuous-time chase camera, chassis roll and ground depth smoothing.
- Ambient traffic and pedestrian density tuning, with the corrected `mcAmbientDensityTuning` field offsets.
- Texture cache sizing that takes `texture_cache_misses` to zero.

Fixes made directly in LARecomp:

- **Unclickable setup wizards.** ReXGlue moved windowing and input to SDL3, but the ISO installer and the save import wizard still pumped messages with Win32 `PeekMessageW`, which never drains SDL3's event queue. ImGui received no mouse events at all, so the buttons did nothing.
- **Access violation on the aspect ratio patch.** `flt_8201E7EC` sits in `.rdata`, which the XEX loader maps read-only. Once `g_guest_mem` was actually populated, the patch stopped exiting early and wrote straight into a read-only page. It now unprotects the page first.
- **Ambient density tuning did nothing.** The hook was placed after the `density_tuning.xml` parse, on a code path that never executes. Moved to the constructor epilogue at `0x826F5CA0`, where all 32 zones apply.
- **Pause menu crash on SAVE SETTINGS.** The custom row installer clears the list's table-source pointer, and the game's menu update path dereferences it without a null check.
- **Settings that disabled each other.** The FPS cap and the city LOD slider were gated behind the frame delta option, so turning that off silently switched both off too. The option was also named "60 FPS" while sitting directly above "FPS LIMIT"; it is now REAL FRAME DELTA.
- **Save button replaced with auto-save**, since every setting already applied immediately and the button existed only to write the file.
- **Log noise.** A routine "entry not found, create it" branch logged at warning level, producing about 180 warnings per session and burying the real ones. Now 10.
- **Clean builds were broken.** `enable_language(RC)` picked Microsoft `rc.exe`, which cannot parse clang's line markers and fails with `RC2019`.
- Frame-time instrumentation, and the diagnosis of the vblank interrupt storm behind the long-session frame rate collapse.
- **D3D fence spin-wait throttling (`Patch_FenceSpinThrottle`).** Replaced the unconstrained PowerPC pipeline NOP busy-wait loop (`mr r31, r31`) in `sub_82412F98` (called by `D3DDevice_BlockOnFence`) with host CPU yielding (`YieldProcessor()` and adaptive `SwitchToThread()`), dropping Render Thread CPU load from 98.8% to 82.2% during fence waits.
- **Single-tile un-tiled rendering (`Patch_SingleTile` & `Patch_EdramLimit`).** Raised the internal EDRAM budget clamp from 2,048 tiles (10 MB console limit) to 4,096 tiles (20 MB ReXGlue limit). Guarded `Patch_SingleTile` to strictly target the main scene framebuffer (`r17 == 0`) while leaving offscreen passes native (`r17 != 0`), eliminating 2–3× multi-tile splitting overhead and yielding a 1.5× to 1.6× FPS boost (+15 to +27 FPS in dense areas) without breaking the pause menu or orbital camera. Single tile is now off by default (`single_tile`).
- **Elimination of PM4 profiler overhead in ReXGlue SDK.** Identified and eliminated ~480,000 `QueryPerformanceCounter` calls per second (`PROFILE_SCOPE_US`) issued on every PM4 packet in `rexgpu-xenos`, which consumed 25.1% CPU of the bottleneck `GPU Commands` thread. Compiling out perf counters recovered this overhead, lifting dense area framerates into the 80–88+ FPS bracket.
- **Adaptive texture cache limits & D3D12 primary buffer submission.** Replaced hardcoded texture cache overrides with a universally safe 2560 MB soft / 4096 MB hard baseline that prevents VRAM exhaustion on 6 GB and 8 GB GPUs while respecting user TOML overrides on high-VRAM cards (12 GB–24 GB). Enabled `d3d12_submit_on_primary_buffer_end` to allow asynchronous overlap of GPU rendering with CPU command recording; it was later measured about 7% slower on a GTX 1650 and is now off by default.
- **Guest profiler 144 FPS / GPU Commands call-stack sampling.** Added `profile_gpu_commands.ps1` helper for targeting `GPU Commands` with `RtlVirtualUnwind` stack sampling at 144 FPS / 7.0ms threshold.

**[RenanQueiroz](https://github.com/RenanQueiroz)**, LARecomp developer since October 2026:

- Most of LARecomp's own renderer, which replaces the emulated Xbox 360 GPU with Direct3D 12, Vulkan and Metal, and the builder that makes its shaders from your game files.
- The graphics features on top of it, among them HDR, ambient occlusion, reflections, volumetric light, ray tracing, upscaling and frame generation, and pictures for ultrawide and taller screens.
- The native Linux and Mac versions.
- Keyboard and mouse support, controller switching and prompts, and DualSense triggers.
- Much of online play and its servers, on the foundation mzzvxm laid, and play between Windows, Linux and Mac.
- The settings groundwork behind the menus, crash reports on Linux and Mac, and the scene and camera tools the renderer is tested with.
- The LARecomp launcher.

**[Foxxyyy](https://github.com/Foxxyyy)**, for reverse-engineering work on **[CodeX.Games.MCLA](https://github.com/Foxxyyy/CodeX.Games.MCLA)**: the RAGE `RSC5` resource format, type layouts and string databases behind the typed structures used here, and the texture tiling and size maths the mod loader ports from its code (`RPF3/Rpf3Crypto.cs`).

**[ReXGlue Team](https://github.com/rexglue/rexglue-sdk)**, for the Xbox 360 static recompilation toolkit and runtime.

**[Bend Studio](https://www.bendstudio.com/blog/inside-bend-screen-space-shadows/)**, for the screen-space shadows implementation. Copyright 2023 Sony Interactive Entertainment, licensed under Apache 2.0; the source and licence are in `thirdparty/bend-sss`.

**NVIDIA DLSS** and **NVIDIA Reflex**. LARecomp uses NVIDIA DLSS Super Resolution and Ray Reconstruction through Streamline on Windows and NGX on Linux. It uses NVIDIA Reflex through the driver and through Streamline for DLSS Frame Generation on Windows. NVIDIA, NVIDIA RTX, DLSS and Reflex are trademarks and/or registered trademarks of NVIDIA Corporation in the U.S. and other countries. NVIDIA's licences are copied next to the executable with the runtime files (`nvngx_dlss_license.txt`, `reflex_license.txt`, `streamline_license.txt`, `streamline_third_party_licenses.md` on Windows and `nvidia_dlss_license.txt` on Linux).

**NVIDIA Real-Time Denoisers (NRD)**. LARecomp can use NRD to filter ray-traced lighting and shadows. CMake fetches the pinned NRD sources from NVIDIA, verifies their SHA-256 hashes and builds the optional component on your PC. Its licence and dependency notices are installed beside the local library in `nrd/`. [NVIDIA NRD source](https://github.com/NVIDIA-RTX/NRD) · [Notice files](NOTICE)

**AMD FidelityFX** and **AMD Anti-Lag 2**. LARecomp uses FidelityFX Super Resolution (FSR 1, FSR 3.1, FSR 4) and CAS for upscaling and sharpening, and AMD Anti-Lag 2. The FidelityFX SDK is under the MIT licence, copied next to the exe with its files (`amd_fidelityfx_license.md`). AMD FidelityFX, FSR and Radeon are trademarks of Advanced Micro Devices, Inc.

**Intel XeSS** and **Intel Xe Low Latency (XeLL)**. On Windows, LARecomp supports XeSS Super Resolution, XeSS Frame Generation and XeLL on compatible hardware. Intel, XeSS and XeLL are trademarks of Intel Corporation or its subsidiaries. The build copies Intel's licence and third-party notices next to the runtime files (`xess_license.txt`, `xess_third_party_programs.txt`).

**Apple MetalFX**. On supported Macs, LARecomp uses MetalFX for upscaling and frame generation. It uses [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) to translate shaders to Metal under the Apache 2.0 licence.

**Microsoft DirectX Shader Compiler**. The shader compiler's notices are in `D3D12/` (`LICENSE-LLVM.txt` and `LICENCE-MIT.txt`). Windows builds also include Microsoft's terms for DXIL and the Direct3D 12 Agility SDK (`LICENSE-MS.txt` and `LICENSE-MS-D3D12.txt`).

**[SDL GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB)**, for the controller mappings in `assets/gamecontrollerdb.txt`, under the zlib licence.

**Stephen Hill**, MJP and David Neubelt. The ACES fitted tone curve is adapted from [Baking Lab](https://github.com/TheRealMJP/BakingLab/tree/c3868af50d72afc13cdfe513a1e0c6a4fafdac8c), under the MIT licence ([licence](LICENSES/bakinglab_mit.txt)).

**Polyphony Digital Inc.** The GT7 tone mapper is adapted from the [SIGGRAPH 2025 course reference](https://blog.selfshadow.com/publications/s2025-shading-course/pdi/supplemental/gt7_tone_mapping.cpp), under the MIT licence ([licence](LICENSES/gt7_mit.txt)).

**Benjamin Wrensch (Missing Deadlines)**. The AgX tone mapper is adapted from [Minimal AgX](https://iolite-engine.com/blog_posts/minimal_agx_implementation), under the MIT licence ([licence](LICENSES/minimal_agx_mit.txt)). Its values originate in Troy Sobotka's AgX configuration.

**libmspack**, by Stuart Caie (v1.12, [kyz/libmspack](https://github.com/kyz/libmspack)). LARecomp reads the game's compressed files with libmspack's LZX decoder. libmspack is under the GNU LGPL 2.1 and is a separate DLL, `larecomp_mspack.dll` (`liblarecomp_mspack.so` on Linux), next to the exe, so you can replace it with a build of your own. Its licence and a short notice are copied next to it (`larecomp_mspack_license.txt`, `larecomp_mspack_notice.txt`; the repository keeps them in `LICENSES/`), and the library's source is the submodule `thirdparty/libmspack`.

**Zstandard (zstd)**, by Meta Platforms, Inc. and affiliates ([facebook/zstd](https://github.com/facebook/zstd), v1.5.7). LARecomp compresses the ray tracing data it builds on your PC from your game files with zstd, under its BSD 3-Clause licence (Copyright (c) Meta Platforms, Inc. and affiliates; the licence text is `thirdparty/LAR-XenosRecomp/thirdparty/zstd/LICENSE`, and the library is built into the exe).

**ARC DTrade**, who made the LARecomp logo font for the project: the word mark and the LAR app icon.

**Rockstar San Diego**, who made the game.

## License

LARecomp is free software under [GPL-3.0-only](LICENSE) with
[additional terms](LICENSE-ADDITIONAL-TERMS.md).
See [NOTICE](NOTICE) for attribution and third-party license information.

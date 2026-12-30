<p align="center">
  <a href="https://larecomp.com">
    <picture>
      <source media="(prefers-color-scheme: light)" srcset=".github/images/logo-black.png">
      <img src=".github/images/logo.png" alt="LARecomp" width="640">
    </picture>
  </a>
</p>

<p align="center">
  A free, unofficial PC port made by fans, for Windows, Linux and Mac. Bring your own copy of the game.
</p>

<p align="center">
  <a href="https://github.com/mzzvxm/LARecomp/releases"><b>Download</b></a> &nbsp;·&nbsp;
  <a href="https://github.com/mzzvxm/LARecomp/wiki">Wiki</a> &nbsp;·&nbsp;
  <a href="https://larecomp.com">Website</a> &nbsp;·&nbsp;
  <a href="https://discord.gg/LARecomp">Discord</a>
</p>

---

LARecomp is a static recompilation project built on the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk). It translates the code from your own Xbox 360 copy to run on your PC, with a new renderer on Direct3D 12, Vulkan or Metal.

> [!IMPORTANT]
> **LARecomp does not distribute any game assets or game code.** You must bring your own legally obtained copy of the game. We do not provide game files or links to them, so please do not ask for them. [How to dump your disc](https://github.com/mzzvxm/LARecomp/wiki/Dumping-Your-Game).

## Install

Get the launcher from the [latest release](https://github.com/mzzvxm/LARecomp/releases).

| System | File |
|---|---|
| Windows | `LARecompLauncher.exe` |
| Linux | the `-x86_64.AppImage` file, marked as executable |
| Mac (Apple silicon, macOS 26+) | `LARecomp-Launcher-macOS-arm64.zip` |

1. Press **Start** and pick your Complete Edition `.iso` (USA or Europe), or the folder with `default.xex`.
2. Choose where to install. It takes about 6 GB plus the game files.
3. Choose **Stable** and press **Install**. The launcher downloads what it needs and builds the game on your machine.
4. Press **Play** and create a profile. Xenia and RPCS3 saves can be imported here.

The launcher is not signed, so Windows and macOS will warn you the first time. On Windows use **More info > Run anyway**. On Mac use **System Settings > Privacy & Security > Open Anyway**.

Stuck? Try [Getting Started](https://github.com/mzzvxm/LARecomp/wiki/Getting-Started) and [Troubleshooting](https://github.com/mzzvxm/LARecomp/wiki/Troubleshooting), or ask on [Discord](https://discord.gg/LARecomp).

## Reporting a bug

1. In the launcher, open **Help** and press **Copy diagnostics**. If the install failed, press **Copy report and open GitHub** instead.
2. Open a [problem report](https://github.com/mzzvxm/LARecomp/issues/new?template=problem-report.yml), say what happened and paste what you copied.
3. Attach `game-log-for-report.txt` from the `logs` folder of your install, if it is there.

Reports are public, so check them for personal details before you post.

## What's in it

<table>
<tr><td><b>Frame rate</b></td><td>30 to 240 FPS, or no limit, with physics, traffic and camera at the right speed</td></tr>
<tr><td><b>Screens</b></td><td>Ultrawide, 16:10, 4:3 and portrait, with a HUD you can move to the edges</td></tr>
<tr><td><b>Graphics</b></td><td>HDR, ambient occlusion, volumetric light, ray traced shadows and reflections</td></tr>
<tr><td><b>Upscaling</b></td><td>DLSS, FSR, XeSS and MetalFX, with frame generation where the card supports it</td></tr>
<tr><td><b>Online</b></td><td>Server browser, friends, rooms of up to 31 players and races of up to 16</td></tr>
<tr><td><b>Mods</b></td><td>Cars, wheels, maps, textures and your own MP3s on the radio</td></tr>
<tr><td><b>Garage</b></td><td>Carbon fiber on any group of parts, saved with the car</td></tr>
<tr><td><b>Controls</b></td><td>Keyboard and mouse, controllers, wheels and DualSense triggers</td></tr>
</table>

Press **F6** in game for servers, friends and mods. Everything else is under **SETTINGS** in the pause menu. What the graphics menu offers depends on your card.

More on the wiki: [online play](https://github.com/mzzvxm/LARecomp/wiki/Online-Play), [mod loader](https://github.com/mzzvxm/LARecomp/wiki/Mod-Loader), [custom music](https://github.com/mzzvxm/LARecomp/wiki/Custom-Music), [photo mode](https://github.com/mzzvxm/LARecomp/wiki/Photo-Mode), [all settings](https://github.com/mzzvxm/LARecomp/wiki/Settings-Reference).

## Building

Only needed if you want to work on the code.

- [LAR-RXSDK](https://github.com/mzzvxm/LAR-RXSDK), branch `LARecomp`. The official ReXGlue releases will not work.
- CMake 3.25+ and Ninja
- Clang 23.1.7 on Windows and Linux, or Apple Clang 17+ with the macOS 26 SDK. MSVC will not build it.
- On a Mac, also the [Vulkan SDK](https://vulkan.lunarg.com/sdk/home) 1.4.328 or newer. Run `source setup-env.sh` from its folder in the terminal you build from.

Copy your `default.xex` to `out/build/win-amd64-release/assets/default.xex`. Codegen reads it from there on every system. Then:

```powershell
git submodule update --init --recursive
<sdk>\bin\rexglue.exe codegen larecomp_manifest.toml
cmake --preset win-amd64-relwithdebinfo -DCMAKE_PREFIX_PATH=<sdk>
cmake --build out/build/win-amd64-relwithdebinfo
```

The release presets are `win-amd64-release`, `linux-amd64-release` and `mac-arm64-release`. To build the SDK together with the game, use `-DREXSDK_DIR=<LAR-RXSDK checkout>` instead of `CMAKE_PREFIX_PATH`.

<details>
<summary>Where the game looks for its files</summary>

<br>

The folder needs `default.xex` and the `xarchive_*.rpf` files. It is searched in this order:

1. `--game_data_root` on the command line
2. The `MCLA_GAME_DATA` environment variable
3. The folder used by the last ISO install
4. `MCLA_Game_Files/`, `game/` or `assets/` next to the executable, then in each folder above it

If nothing is found, the game offers to install from an ISO.

</details>

<details>
<summary>Build options</summary>

<br>

| Option | Values |
|---|---|
| `LARECOMP_CPU_LEVEL` | `baseline` (default, x86-64-v2), `x86-64-v3`, `x86-64-v4` |
| `LARECOMP_TRANSLATED_CPU` | `same` (default), `native`, or `CPU:+feature,-feature,...` |
| `LARECOMP_BUILD_CHANNEL` | `DEV` (default), `PREVIEW` |
| `LARECOMP_RELEASE_VERSION` | a version such as `1.0.0` |
| `LARECOMP_BUILD_COMMIT` | full commit hash, for source archives without Git |

A `native` build only runs on machines with the same CPU features. The game checks this when it starts.

</details>

<details>
<summary>Building caches ahead of time</summary>

<br>

The game makes these by itself the first time it needs them. To make them earlier:

| Command | Builds |
|---|---|
| `larecomp --build_shader_packs` | shaders, from your game files |
| `larecomp --precache_pipelines` | the graphics driver's pipeline cache |
| `larecomp --build_city_pack` | city geometry for ray tracing, about 250 MB |

</details>

<details>
<summary>Linux notes</summary>

<br>

- Builds made with the system compiler need libstdc++ 13 or newer: SteamOS 3.5, Ubuntu 24.04, Fedora 39 or an up to date Arch. An error about a missing `GLIBCXX` version means yours is older.
- DLSS needs an RTX card and NVIDIA's proprietary driver. DLSS Frame Generation is Windows only.
- People are playing on the Steam Deck, but we do not have one to test with. If something breaks there, please [report it](#reporting-a-bug).

</details>

[Working on the code](https://github.com/mzzvxm/LARecomp/wiki/Working-on-the-Code) explains the hooks and the source layout. Pull requests are welcome.

## Credits

**[mzzvxm](https://github.com/mzzvxm)** started LARecomp in 2025 and maintains it: the ReXGlue port and [SDK fork](https://github.com/mzzvxm/LAR-RXSDK), most of the engine hooks, the pause menu and settings, the ISO installer, save import, custom music and the mod loader.

**[BadassBaboon](https://github.com/BadassBaboon)** made the game run right above 30 FPS, first in [a separate fork](https://github.com/BadassBaboon/midnightclub): real frame delta, frame pacing, the frame limiter, camera and suspension smoothing, and traffic density. Also a long list of performance and crash fixes here.

**[RenanQueiroz](https://github.com/RenanQueiroz)** wrote most of the renderer and its graphics features, the Linux and Mac versions, keyboard and mouse support, much of online play and its servers, and the launcher.

**Graine25** contributed code.

**[Foxxyyy](https://github.com/Foxxyyy)** reverse engineered the game's file formats for [CodeX](https://github.com/Foxxyyy/CodeX.Games.MCLA). The mod loader's texture code is ported from it.

**ARC DTrade** made the logo font and the app icon.

Thanks to the [ReXGlue team](https://github.com/rexglue/rexglue-sdk) for the recompiler and runtime, and to Rockstar San Diego for the game.

<details>
<summary>Third-party software</summary>

<br>

| Project | Used for | License |
|---|---|---|
| [Plume](https://github.com/mzzvxm/plume) | Direct3D 12, Vulkan and Metal | MIT |
| NVIDIA DLSS, Reflex | upscaling, ray reconstruction, frame generation, latency | NVIDIA, copied next to the game |
| [NVIDIA NRD](https://github.com/NVIDIA-RTX/NRD) | optional denoiser, built on your PC | NVIDIA, installed in `nrd/` |
| AMD FidelityFX, Anti-Lag 2 | FSR, sharpening, latency | MIT (FidelityFX), copied next to the game |
| Intel XeSS, XeLL | upscaling, frame generation, latency | Intel, copied next to the game |
| [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) | shaders for Metal and MetalFX | Apache 2.0 |
| DirectX Shader Compiler, Agility SDK | shaders on Windows | in `D3D12/` |
| [Bend Studio](https://www.bendstudio.com/blog/inside-bend-screen-space-shadows/) screen-space shadows | contact shadows, © 2023 Sony Interactive Entertainment | Apache 2.0, `thirdparty/bend-sss` |
| [libmspack](https://github.com/kyz/libmspack) by Stuart Caie | reading the game's files, as a separate library you can replace | LGPL 2.1, `LICENSES/` |
| [Zstandard](https://github.com/facebook/zstd), © Meta Platforms, Inc. | compressing ray tracing data | BSD 3-Clause |
| [SDL GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) | controller mappings | zlib |
| [Baking Lab](https://github.com/TheRealMJP/BakingLab/tree/c3868af50d72afc13cdfe513a1e0c6a4fafdac8c) by Stephen Hill, MJP and David Neubelt | ACES tone curve | [MIT](LICENSES/bakinglab_mit.txt) |
| [GT7 tone mapper](https://blog.selfshadow.com/publications/s2025-shading-course/pdi/supplemental/gt7_tone_mapping.cpp) by Polyphony Digital | tone mapping | [MIT](LICENSES/gt7_mit.txt) |
| [Minimal AgX](https://iolite-engine.com/blog_posts/minimal_agx_implementation) by Benjamin Wrensch, from Troy Sobotka's AgX | tone mapping | [MIT](LICENSES/minimal_agx_mit.txt) |

NVIDIA, NVIDIA RTX, DLSS and Reflex are trademarks and/or registered trademarks of NVIDIA Corporation in the U.S. and other countries. AMD FidelityFX, FSR and Radeon are trademarks of Advanced Micro Devices, Inc. Intel, XeSS and XeLL are trademarks of Intel Corporation or its subsidiaries.

[NOTICE](NOTICE) has the full list.

</details>

## License

[GPL-3.0-only](LICENSE) with [additional terms](LICENSE-ADDITIONAL-TERMS.md).

If you use code from LARecomp, your whole project has to be released under the same license, with its source published and LARecomp credited. Private and uncredited copies break the license.

## Legal

LARecomp is an unofficial fan project. It is not affiliated with, sponsored by or endorsed by Rockstar Games, Take-Two Interactive or Microsoft. Rockstar Games, Take-Two Interactive, Xbox and the names of their games are trademarks of their respective owners, and we only use them to say what LARecomp works with.

We make no money from it. LARecomp is free, we sell nothing, and we don't take donations or payments of any kind. It's a passion project by people who love this game. If somebody asks you for money for LARecomp, it isn't us.

None of the game's code, art, music or other files are in this repository or in anything we release. The launcher translates the game on your own PC, from your own copy, and LARecomp can't run without one. Your finished build contains the game's code, so please don't pass it on. Pirated copies, and links to them, aren't allowed on our Discord or our website.

If you own the rights to something here and see a problem, please [open an issue](https://github.com/mzzvxm/LARecomp/issues) or message a moderator on [Discord](https://discord.gg/LARecomp), and we'll look into it right away.

# The contract between the game and the launcher

The game says things about itself in JSON files, and the launcher reads them instead of hard-coding them. The files, their schemas
(`schemas/`), golden examples (`examples/`) and the validator (`validate_contract.py`) live here.

| File | Written by | Schema |
| --- | --- | --- |
| `launcher-recipe.json` (repo root) | by hand | `schemas/launcher-recipe.schema.json` |
| `cmake/deps.json` | by hand | `schemas/deps.schema.json` |
| `install-manifest.json` (next to `larecomp.exe`) | CMake at configure time | `schemas/install-manifest.schema.json` |
| `larecomp.exe --describe` (stdout) | CMake at configure time, embedded in the exe | `schemas/describe.schema.json` |
| `settings-ui.json` (`--dump_settings_ui`) | the exe | `schemas/settings-ui.schema.json` |
| `machine.json` (`--probe_machine`, and every start) | the exe | `schemas/machine.schema.json` |

Check the checked-in recipe and dependency pins with `--strict` to fail on errors or warnings. The selftest also checks every
contract example, including the dependency example and the machine fleet.

    python -I documentation/contract/validate_contract.py --strict launcher-recipe.json cmake/deps.json
    python -I documentation/contract/validate_contract.py --selftest

## Local dependency kits

The launcher's dependency kit reader uses `kits`. CMake reads `local_kits` for local
builds. The NRD and `fidelityfx_linux` source entries pin each input at a full commit with a SHA-256 for
each file. Linux DXC uses an archive hash and extracted file hashes shared by the
game shader compiler setup and the NRD build. The optional build checks the
Windows DXC notices against the same archive used by the Windows host compiler.

The recipe's `optional_components` array names components built locally after the
game. The known identifier `nrd` asks the launcher to build the NRD component;
if it cannot be built, setup continues and the game uses its fallback denoiser.
Unknown identifiers are ignored by launchers that do not support them.

To build the local NRD component, configure with an absolute
`LARECOMP_NRD_INSTALL_ROOT` and build the `larecomp_nrd_local` target explicitly.
It requires CMake 3.30 or newer and native x64 Clang from the platform's kit.
`LARECOMP_NRD_OFFLINE=ON` uses the verified input cache. For a fresh component build,
`LARECOMP_NRD_KEEP_SCRATCH=ON` retains the build tree and builds the developer probe.

Use separate launcher-owned `LARECOMP_NRD_INPUT_CACHE` and `LARECOMP_NRD_SCRATCH`
directories for the optional kit. Close the game before updating or removing it.
For a launcher install, set `LARECOMP_NRD_INSTALL_ROOT` to `<install>/build`.
On success or verified reuse, the target writes `<install>/build/nrd/receipt.txt`
and `toolchain-key.txt`. Stage the latter as `<install>/game/nrd-toolchain-key.txt`
beside the game executable. The game finds `<install>/build/nrd` and the staged key
itself, including when started directly. Keep the component and its notices in
this local subtree. Developers can override both values together with
`LARECOMP_NRD_DIRECTORY` and `LARECOMP_NRD_TOOLCHAIN_KEY`.

The `larecomp-nrd-3` receipt binds the build and file hashes to the install path
and the Windows or Linux machine identifier. Exclude the kit from install imports
and portable backups. Rebuild locally after moving or restoring the game or
updating from an older NRD receipt. A changed machine identifier needs one
rebuild, for example after a Windows reset or a WSL distro re-import that replaces
its identifier. A refresh interrupted during staging leaves the component
unavailable until the target succeeds on retry. Normal game setup and launch
work without NRD. The developer probe and successful build's toolchain key can be
passed to `cmake/tests/nrd_receipt_test.py` to check the receipt's machine binding.

For opt-out or withdrawal, clear both overrides and remove the staged
`game/nrd-toolchain-key.txt` and `build/nrd/receipt.txt` before deleting the local
kit. The component owns the files listed in the receipt, the receipt itself,
`toolchain-key.txt`, `shaders/`, `.build.lock` and the `.part` files used to stage
them. A rollback or an update stopped after the component build can leave the old
game with a key that does not match the new component; it uses the fallback until
the next successful setup.

## Compatibility rules for launchers that are older than the game

A player can have a launcher that is older than the game version it is asked to set up or run. Two top-level fields in every contract
file say what an older launcher must do:

- `min_reader` (integer) is the contract-format gate: the oldest contract reader that renders the file correctly. A launcher whose
  reader version is lower stops and says to update the launcher.
- `min_launcher` (optional string, 1 to 4 dot-separated non-negative integers, for example `"1.0.0"` or `"1.336.600"`) is the program
  gate: the oldest launcher program (the app the player runs) that can set up or run this game version. A launcher whose own version is
  lower must not build or update to this game version. It shows a "get the newer launcher" screen and keeps the install it has. The
  file having no `min_launcher` means no requirement. A launcher that cannot parse the value ignores it.

The rules:

1. **Bump `min_launcher` only when a game change needs launcher code** (a new setup action, a new launcher feature the game relies
   on), and set it to the version of the first launcher that has that code. A game change that an old launcher already handles does
   not raise it.
2. **Bump `min_reader` only for a format break** (a renamed or removed field, a changed meaning of an existing field). Adding a field
   is not a break.
3. **Unknown fields MUST be ignored by readers.** The schemas do not forbid extra properties, and a reader never fails on one.
4. **An unknown action in `install-manifest.json`:** an action is optional when it has `"never_fails_setup": true` (every action
   today does). A launcher that does not know how to run an optional action (an unknown stdout `grammar`, an unknown fact in its
   `when`) MUST skip it and write one log line saying which action and why. A launcher that cannot run an action that is not
   optional is too old: it stops with the "get the newer launcher" screen and keeps the install it has.
5. **The value is the launcher's own version scheme**, `<major>.<days since 2026-01-01>.<minute of day>` (for example `1.332.480`).
   Versions are compared component by component as numbers, and a missing component counts as 0. `launcher-recipe.json` at the
   repo root is the only place to edit it: change its `min_launcher` and nothing else.
   - `install-manifest.json` and the `--describe` text take it from the recipe when CMake configures
     (`larecomp_recipe_min_launcher` in `cmake/InstallManifest.cmake`); a value that is not 1 to 4 numbers separated by dots stops the
     configure with a plain message.
   - `settings-ui.json` and `machine.json` take it from the same CMake value (`settings_ui_data.h` and a compile definition of
     `machine_facts.cpp`).
   - `cmake/deps.json` is read by hand-written CMake and is not generated: it carries a copy. `cmake/tests/install_manifest_test.py`
     fails when the copy differs from the recipe, so a bump that forgets it is caught; copy the value there.
   - The files in `examples/` are snapshots and carry the value of `examples/launcher-recipe.example.json`; they only change when the
     contract's own examples change. `validate_contract.py` fails when the files of one run (the recipe among them) disagree.
6. **A launcher reads `launcher-recipe.json` of a target commit before it checks that commit out** (`git show <commit>:launcher-recipe.json`),
   to apply the two gates above. So the recipe stays small, valid JSON, and `min_launcher` and `min_reader` stay top-level keys near
   the top of the file.
7. **Any entry in the recipe's `steps` array or any stdout grammar of 2 or later requires `min_launcher` above `1.0.0`.** Set it to
   the first launcher version that supports the steps or grammar in use. An absent or empty `steps` array is valid at `1.0.0`.

Which place the newer launcher comes from is not part of the contract; the launcher shows its own.

`install.dlss_files` is the preferred name for the presence of the DLSS runtime. The install manifest and machine document
also write `install.streamline_files` with the same probe or value so version 1 launchers can keep using it. Launchers that
know both names prefer `install.dlss_files` and fall back to the older name for older game builds.

## SDK pin and prebuilt kit

`launcher-recipe.json` can name the exact LAR-RXSDK revision in `sdk.commit`. Use 40 lowercase hexadecimal digits and match
`tools/release/lar-rxsdk.pin`. The release tooling reads that file, and the contract validator checks the recipe against it.
`sdk.prebuilt.options` lists the prebuilt kit's CMake options as `NAME=VALUE` strings. The current kit uses
`REXGLUE_ENABLE_TRACY=OFF`.

Before pushing a game commit that moves the SDK pin, publish the LAR-RXSDK release `sdk-<12>` and its
`sdk-prebuilt-<12>.json` asset, where `<12>` is the first 12 characters of the new commit. Verify that its prebuilt kits match the
recipe's options. Update the pin file, recipe and recipe example together.

## Code generation and setup actions

- `launcher-recipe.json` can supply `codegen.place`, a map from a name in `codegen.inputs` to a path relative to the source checkout.
  Place each mapped input at its destination before invoking codegen. For the checkout's own recipe, the validator (Python 3.11 or
  newer) reads the explicit TOML argument to `rexglue codegen` and checks that `default.xex` goes to the exact `[entrypoint].file_path`
  relative to that manifest's directory, including case. Both platforms currently use `out/build/win-amd64-release/assets/default.xex`.
  A legacy recipe that omits `codegen.place` uses that same destination.
- An install-manifest action's `stdout` describes its progress and result records. `prefix` identifies lines belonging to that
  action. Grammar 1 ends with `<prefix>result|<status>|<detail>`. When supplied, `ok_results` lists the successful status tokens
  in that record. The process exit codes are declared separately in `exit`.
- The optional `install-manifest.json` field `launch.program` is the game executable relative to the staged game folder. The
  optional `files.join_status`, `files.machine` and `files.settings_ui` paths are relative to that same folder. The latter two
  give the default output locations for `probe_machine` and `dump_settings_ui` when the target exports those contracts.
  `machine.json`'s optional `paths` object reports the locations resolved by the running game or probe, such as
  `paths.game_data_root`, `paths.config_file`, `paths.saves_root`, `paths.cache_root` and `paths.logs`.

## Bounce controls

The native renderer exposes these live choices under **Graphics → Lighting and Shadows**. Match launcher controls by row ID
and write the associated setting key. The preset cells below are the saved values for the 1128 game pin `5e1f0781`.

| Exported row ID and label | Setting | Choice labels in order | VANILLA / ENHANCED / ENHANCED RT |
| --- | --- | --- | --- |
| `PM_RxGpuSsgi` · BOUNCE LIGHT | `mcla_gpu_ssgi` | OFF / HIGH / ULTRA | `off` / `off` / `high` |
| `PM_RxGpuRtGi` · BOUNCE LIGHT RT | `mcla_gpu_rt_gi` | OFF / HIGH / ULTRA | `off` / `off` / `high` |
| `PM_RxGpuSsgiLevel` · BOUNCE STRENGTH | `mcla_gpu_ssgi_intensity` | 1 / 2 / 3 / 4 / 5 | `default` / `default` / `default` |
| `PM_RxGpuLightBounce` · LIGHT BOUNCE | `mcla_gpu_light_bounce` | OFF / ON | `off` / `on` / `on` |

When ambient occlusion is off, the screen-space row is disabled. BOUNCE LIGHT RT stays listed and is disabled with
`(NO RT GPU)` at RT tier `none`, or `(NOT READY)` when the probe update is unavailable. A live `(VRAM)` warning leaves
the RT choice editable. BOUNCE STRENGTH controls both GI paths and is editable when either can contribute. LIGHT BOUNCE
controls moving lights such as headlights, tail lights and neon independently. The two quality settings accept legacy
`auto` in saved config. Their player choice lists contain OFF, HIGH and ULTRA. The raw `mcla_gpu_ssgi_strength` override
and the quarter-size bounce row carry debug metadata.

### Check a tester-drop export

From the public source checkout, set `$SdkInstall` to the prepared SDK kit, `$SdkSource` to its source tree,
`$Clang` to clang++, `$ReceiptDir` to an existing evidence directory and `$SettingsUiTest` to the standalone
`larecomp_settings_ui_test` executable.

```powershell
$sourceDump = Join-Path $ReceiptDir 'source'
python -I -B tools/check_settings_dump.py --clang $Clang --sdk $SdkInstall --sdk-source $SdkSource --out $sourceDump
if ($LASTEXITCODE -ne 0) { throw 'Source settings UI export failed' }
& $SettingsUiTest --bounce-export (Join-Path $sourceDump 'settings-ui.json') documentation/contract/examples
if ($LASTEXITCODE -ne 0) { throw 'Source bounce settings contract failed' }
```

After the tester drop, set `$GameExe` to the staged executable for the captured attempt and `$GameSha` to that
attempt's full game commit.

```powershell
$catalog = Join-Path $ReceiptDir 'settings-ui.bounce.json'
& $GameExe "--dump_settings_ui=$catalog"
if ($LASTEXITCODE -ne 0) { throw 'Bounce settings export failed' }
if ((Get-Content -Raw $catalog | ConvertFrom-Json).generated.commit -ne $GameSha) { throw 'Settings UI pin mismatch' }
python -I -B tools/check_settings_ui.py $catalog
if ($LASTEXITCODE -ne 0) { throw 'Settings UI validation failed' }
& $SettingsUiTest --bounce-export $catalog documentation/contract/examples
if ($LASTEXITCODE -ne 0) { throw 'Bounce settings contract failed' }
```

For each Fresh or forced Repair readback, match the staged executable hash and launcher hash to the rehearsal receipt.
Compare the rows in the real Graphics captures or UI readback with the export using the attempt's selected
renderer, `machine.json` and saved preset. Capture the ordered choices, selected values and disabled reasons if the
existing screenshots show only the closed controls. Record missing capability or UI evidence as pending and preserve any
exact-pin mismatch alongside its export, machine facts, screenshot or readback. The public fixtures exercise no-RT,
D3D12, Vulkan and a Steam Deck case where the RT tier and rung differ.

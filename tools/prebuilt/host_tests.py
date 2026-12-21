"""Build and run standalone CMake tests in a clean checkout."""

import json
import os
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from urllib.request import urlopen

from build import SDK_RELEASES, configure_options, fetch, provision, read_json, unpack

ROOT = Path(__file__).resolve().parents[2]
PLATFORM = {"darwin": "macos", "win32": "windows", "linux": "linux"}[sys.platform]
RETAIL = {"gbuffer_material", "variant_golden", "metal_shader_pack"}
RAY_QUERY = {"rt_as_parity", "rtao_trace_device"}
METAL = {
    "metal_auto_hardware", "metal_frame_generation", "metal_convert", "metal_render",
    "metalfx", "metal_temporal", "metal_timestamp", "metal_shader_errors",
}

# Paths passed to tests that inspect source, settings, or contributor fixtures.
SOURCE_ARGUMENTS = {
    ".": "dlss_card_table",
    "contract": "ui_expr",
    "src/settings/ui_rules.toml": "ui_parity",
    "src/gpu": """
        ao_blue_noise ao_fast ao_gbuffer ao_halo ao_paint ao_size ao_stable atmosphere car_refl_noise
        car_rt_ao_noise car_rt_ao_rules car_rt_refl_rules car_rt_scene_rules city_hit_alpha_rules
        city_hit_pool_rules city_refl_noise city_refl_setting city_rt_shadow_noise city_rt_shadow_rules
        city_rt_vulkan color_clear_rules denoiser_setting frame_order gi_apply gi_bounce_carrier gi_cabin
        gi_pixel gi_setting gi_update_rules guest_frame key_guard lamp_shadows mirror_setting nan_guard
        noise_frame noise_resolve pbr_brdf pbr_screen ray_regen_guides resolve_variants
        rr_guides rt_denoise rtao_integration rtao_rules screen_extract screen_hiz_fuse screen_shared
        shadow_filter_noise shadow_filter_resolve shafts_noise side_view_use ssgi_lights ssgi_quarter
        ssgi_stable ssr ssr_rt_rules stencil_ref temporal_menu variant_wait volumetrics_amortize
        volumetrics_inputs volumetrics_noise volumetrics_rules volumetrics_stable vpl_rules
        tone_curve_warp tone_curve_gt7_warp tone_curve_agx_warp tone_curve_select_warp
        city_rt_pane
    """,
    "src": """
        car_chrome_rt_rules car_glass_rules car_rt_hit_rules car_rt_lights_rules car_rt_material_rules
        car_rt_opp_refl_rules car_rt_parked_paint_rules car_rt_traffic_rules city_hit_shade_rules
        city_refl_rules descriptor_count headlight_pass local_lights local_lights_sources mirror_glass_rules
        mirror_overlay_rules mirror_view_join neon_light pbr_rt_hit_rules rpc_toggle rt_emitters_rules
        rt_hit_frame rt_lights rt_world_frame rtao_setting
    """,
    "src/gpu/hlsl": ("contact_trace gi_field_rules hdr_compose shafts_image ssgi "
                     "tone_curve_sources tone_curve_embedded"),
    "src/gpu/hlsl/gbuffer_common.hlsli": (
        "gbuffer_rules gbuffer_variant gbuffer_night gbuffer_day gbuffer_cars"),
    "src/gpu/hlsl/gi_common.hlsli": "gi_frame",
    "src/gpu/hlsl/light_laws.hlsli": "light_frame",
    "src/gpu/hlsl/light_shadow_lookup.hlsli": "shadow_atlas",
    "src/gpu/hlsl/city_hit_common.hlsli": "city_hit_format",
    "tools/gbuffer_materials/sample_table.txt": "gbuffer_materials gbuffer_texture_rows",
}

INPUTS = {name: ROOT / path for path, names in SOURCE_ARGUMENTS.items() for name in names.split()}


def summary(message):
    print(message)
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as out:
        print(message + "\n", file=out)


def mac_packages(work, commit):
    # The bundled Mac front end needs the newer compiler library for SPIR-V.
    short = commit[:12]
    release = f"{SDK_RELEASES}/sdk-{short}"
    with urlopen(f"{release}/sdk-prebuilt-{short}.json", timeout=120) as response:
        fragment = json.load(response)
    sdk = fragment["sdkPrebuiltMac"]
    dxc = fragment["sdkPrebuiltMacDxc"]
    if sdk["sdkCommit"] != commit or sdk["toolchain"] != "macos-arm64":
        raise ValueError("Unexpected Mac SDK revision or toolchain")
    for entry, name, folder in (
        (sdk, f"lar-rxsdk-prebuilt-{short}-macos-arm64.tar.gz", "sdk"),
        (dxc, f"lar-rxsdk-mac-dxc-{short}-v1.9.2609.tar.gz", "dxc"),
    ):
        url = f"{release}/{name}"
        if (entry["url"] != url or entry["architecture"] != "arm64"
                or entry["macosDeploymentTarget"] != "26.0"):
            raise ValueError(f"Unexpected Mac package for {name}")
        unpack(fetch(work / "downloads", url, entry["sha256"], entry["size"]), work / folder)


def toolchain(work, recipe):
    if PLATFORM != "macos":
        provision(ROOT, work, PLATFORM)
        cmake, ninja, _, _, env, options = configure_options(work, PLATFORM)
        if PLATFORM == "linux":
            env["LD_LIBRARY_PATH"] += f":{work}/sdk/lib"
        return cmake, ninja, env, options

    mac_packages(work, recipe["sdk"]["commit"])
    return Path("cmake"), "ninja", os.environ.copy(), [
        "-DCMAKE_POLICY_VERSION_MINIMUM=3.5", f"-DCMAKE_PREFIX_PATH={work}/sdk",
        f"-DLARECOMP_DXC_MACOS_LIB={work}/dxc/lib/libdxcompiler.dylib",
    ]


def nrd_headers(work):
    """Generate only the shader configuration needed for the WARP fixture."""
    kit = read_json(ROOT / "cmake/deps.json")["local_kits"]["nrd"]
    hashes = {entry["path"]: entry["sha256"] for entry in kit["files"]}
    folder = work / "nrd"
    for name in ("Shaders/NRD.hlsli", "CMakeLists.txt"):
        fetch(folder / Path(name).parent, f"{kit['url']}/{name}", hashes[name])
    wrapper = (ROOT / "cmake/nrd/CMakeLists.txt").read_text(encoding="utf-8")
    options = wrapper[wrapper.index("set(NRD_SUPPORTS_"):wrapper.index("set(NRD_SHADERS_PATH")]
    upstream = (folder / "CMakeLists.txt").read_text(encoding="utf-8")
    start = upstream.index("function(to_int_bool ")
    end = upstream.index("\n)", upstream.index('file(WRITE "Shaders/NRDConfig.hlsli"')) + 2
    script = folder / "config.cmake"
    script.write_text(options + upstream[start:end] + "\n", encoding="utf-8")
    subprocess.run(["cmake", "-P", script], cwd=folder, check=True)
    return folder / "Shaders"


def arguments(name, work):
    if name == "identity_adapter":
        cases = "fresh existing unreadable legacy legacyxuid ops client setaside2 importkeeps"
        if PLATFORM == "windows":
            cases += " locked"
        return [[case] for case in cases.split()]
    if name == "draw_stats":
        return [["on"], ["off"]]
    if name == "file_replace":
        return [[work / "replace"]]
    if name == "xess_loader" and PLATFORM == "windows":
        dlls, = (work / "host/_deps").glob("xess-*/members/bin")
        return [[dlls, work / "loader"]]
    dxc = work / "dxc/bin/x64"
    if name in {"resolve_range_warp", "local_lights_warp", "puddle_mask_warp"}:
        return [[ROOT / "src/gpu", dxc]]
    if name == "nrd_bounce_msaa_warp":
        return [[ROOT / "src/gpu", dxc / "dxc.exe", nrd_headers(work)]]
    return [[INPUTS[name]]] if name in INPUTS else [[]]


def programs(build):
    api = build / ".cmake/api/v1/reply"
    model, = api.glob("codemodel-v2-*.json")
    config, = read_json(model)["configurations"]
    tests = {}
    for entry in config["targets"]:
        match = re.fullmatch(r"larecomp_(.+)_test", entry["name"])
        if not match:
            continue
        target = read_json(api / entry["jsonFile"])
        if target["type"] == "EXECUTABLE":
            tests[match[1]] = build / target["artifacts"][0]["path"]
    if not tests.keys() - RETAIL - RAY_QUERY - METAL:
        raise RuntimeError("No standalone host tests found")
    return tests


def test_environment(env, scratch):
    isolated = env | {"LARECOMP_NO_CRASH_DIALOG": "1"}
    for folder, keys in {
        "home": "HOME USERPROFILE",
        "data": "LOCALAPPDATA XDG_DATA_HOME",
        "config": "APPDATA XDG_CONFIG_HOME",
        "cache": "XDG_CACHE_HOME MESA_SHADER_CACHE_DIR",
        "run": "XDG_RUNTIME_DIR",
        "tmp": "TMP TEMP TMPDIR",
    }.items():
        path = scratch / folder
        path.mkdir(mode=0o700, parents=True)
        isolated.update(dict.fromkeys(keys.split(), str(path)))
    if PLATFORM == "windows":
        # Use the isolated local data folder even on systems with Documents.
        local = scratch / "data/larecomp"
        local.mkdir()
        (local / ".moved_from_documents").touch()
    return isolated


def reports_skip(line):
    # Ignore zero skip counts without discarding other notices on that line.
    line = re.sub(rb"\b(?:0 (?:\w+ ){0,2}skipped\b|skipped:\s*0\b(?!\.\d))", b"", line, flags=re.IGNORECASE)
    return re.search(rb"\b(?:skip:|skipped\b|left out\b|not run\b|not compared\b|"
                     rb"0 checks\b|only the reference checks ran\b)", line, re.IGNORECASE)


def ray_probe(exe, work, env):
    backend = "d3d12" if PLATFORM == "windows" else "vulkan"
    # Probe in a separate process so the D3D12 test can enable validation
    # before creating its first device.
    isolated = test_environment(env, work / "scratch/ray-probe")
    probe = subprocess.run([exe, backend, "--probe"], env=isolated, cwd=ROOT, timeout=60, check=False,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = (probe.stdout or b"").decode("utf-8", "replace").strip()
    if output:
        summary(f"rt_as_parity ({backend} probe)\n\n    " + output.replace("\n", "\n    "))
    if probe.returncode == 77:
        return None
    probe.check_returncode()
    return backend


def ray_arguments(backend, work, env):
    isolated = test_environment(env, work / "scratch/ray-shader")
    shader = ROOT / "src/gpu/hlsl/rt_as_parity_cs.hlsl"
    blob = work / "rt-as.bin"
    flags = []
    if PLATFORM == "windows":
        dxc = work / "dxc/bin/x64/dxc.exe"
    else:
        flags = ["-spirv", "-fspv-target-env=vulkan1.2"]
        if PLATFORM == "macos":
            dxc = ROOT / "thirdparty/dxc-bin/bin/arm64/dxc-macos"
            isolated["DYLD_LIBRARY_PATH"] = str(work / "dxc/lib")
        else:
            dxc = work / "dxc/bin/dxc"
            isolated["LD_LIBRARY_PATH"] = str(work / "dxc/lib")
    subprocess.run([dxc, "-T", "cs_6_5", "-E", "main", *flags, "-Fo", blob, shader],
                   env=isolated, cwd=ROOT, check=True, timeout=60)
    return [backend, blob]


def run_tests(tests, work, env):
    unavailable = set()
    failures = []
    blocked = set()
    parity = None
    if RAY_QUERY.intersection(tests):
        stage = "probe"
        try:
            backend = ray_probe(tests["rt_as_parity"], work, env)
            if backend is None:
                unavailable.update(RAY_QUERY)
            else:
                stage = "shader compile"
                parity = ray_arguments(backend, work, env)
        except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
            failure = f"rt_as_parity ({stage})"
            failures.append(failure)
            print(f"::error::{failure}: {error}")
            summary(f"{failure} failed — {error}")
            blocked.add("rt_as_parity")
            if stage == "probe" and "rtao_trace_device" in tests:
                blocked.add("rtao_trace_device")
                summary("rtao_trace_device not run because the ray-query probe failed")
    if METAL.intersection(tests):
        probe = "import Metal\nprint(MTLCreateSystemDefaultDevice() == nil ? 0 : 1)"
        if subprocess.check_output(["swift", "-e", probe], text=True).strip() == "0":
            unavailable.update(METAL)
    for group, reason in [(RETAIL, "retail shaders"), (unavailable & RAY_QUERY, "ray queries"),
                          (unavailable & METAL, "Metal device")]:
        excluded = sorted(group.intersection(tests))
        if excluded:
            summary(f"Requires {reason} (not run) — " + ", ".join(excluded))
    skipped = []
    count = 0
    for name, exe in tests.items():
        if name in blocked or name in unavailable or name in RETAIL:
            continue
        count += 1
        scenarios = [parity] if name == "rt_as_parity" else arguments(name, work)
        for index, args in enumerate(scenarios):
            scratch = work / "scratch" / name / str(index)
            isolated = test_environment(env, scratch)
            print(exe.name, *args)
            try:
                result = subprocess.run([exe, *args], cwd=ROOT, env=isolated, check=False, timeout=900,
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                sys.stdout.buffer.write(result.stdout)
                result.check_returncode()
                for line in result.stdout.splitlines():
                    if reports_skip(line):
                        skipped.append(f"    {name}: {line.decode('utf-8', 'replace')}")
            except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                print(f"::error::{error}")
                failures.append(f"{name} ({index + 1})")
    if skipped:
        summary("Programs reporting skips\n\n" + "\n".join(skipped))
    summary(f"Started {count} host programs. Failed scenarios — {', '.join(failures) or 'none'}")
    if failures:
        raise SystemExit(1)


def main():
    if (ROOT / "generated").exists() or any(ROOT.rglob("*.xex")):
        raise RuntimeError("Host tests require a clean checkout without game data")
    if b"\r\n" in (ROOT / "src/gpu/hlsl/ao_depth_ps.hlsl").read_bytes():
        raise RuntimeError("Host source checks require LF line endings. Check Git autocrlf.")
    work = Path(os.environ["RUNNER_TEMP"]) / "host-tests"
    work.mkdir()
    recipe = read_json(ROOT / "launcher-recipe.json")
    cmake, ninja, env, options = toolchain(work, recipe)
    jobs = "3" if PLATFORM == "macos" else "4"
    cache = [f"-DCMAKE_{lang}_COMPILER_LAUNCHER=ccache" for lang in ("C", "CXX")]

    def run(*args):
        subprocess.run(args, cwd=ROOT, env=env, check=True)

    servers = work / "servers"
    server_compilers = ["-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"] if PLATFORM == "macos" else []
    run(cmake, "-S", "servers", "-B", servers, "-G", "Ninja", *cache, *options,
        *server_compilers)
    run(cmake, "--build", servers, "--parallel", jobs)
    report = work / "servers.xml"
    # A server failure still leaves the independent host tests useful.
    server_result = subprocess.run(
        [cmake.with_name("ctest"), "--test-dir", servers, "--no-tests=error",
         "--output-on-failure", "--output-junit", report], cwd=ROOT, env=env, check=False)
    if report.exists():
        suite = ET.parse(report).getroot()
        summary(f"Server tests — {suite.get('tests')} total, {suite.get('failures')} failed")
    if server_result.returncode:
        print(f"::error::Server tests failed (CTest exit {server_result.returncode})")

    build = work / "host"
    query = build / ".cmake/api/v1/query/codemodel-v2"
    query.parent.mkdir(parents=True)
    query.touch()
    # Disable Ninja regeneration so the SDK's empty source list cannot trigger codegen.
    run(cmake, "--preset", recipe["presets"][PLATFORM], "-B", build, *cache, *options,
        "-DCMAKE_SUPPRESS_REGENERATION=ON", "-DLARECOMP_LTO=OFF", "-DLARECOMP_CPU_LEVEL=baseline")
    tests = programs(build)
    targets = [f"larecomp_{name}_test" for name in tests if name not in RETAIL]
    commands = subprocess.check_output([ninja, "-C", build, "-t", "commands", *targets], env=env)
    if b" codegen " in commands or b"larecomp_recompiled.dir" in commands:
        raise RuntimeError("A test depends on game code")
    run(cmake, "--build", build, "--parallel", jobs, "--target", *targets)
    if PLATFORM == "windows":
        # Tests in subdirectories also load DLLs built in the top-level folder.
        env["PATH"] = str(build) + os.pathsep + env["PATH"]
    run_tests(tests, work, env)
    server_result.check_returncode()


if __name__ == "__main__":
    main()

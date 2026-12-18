#!/usr/bin/env python3
"""A failed fetch of the pinned DXC release stops the configure; the developer option falls back.

Runs FetchDxcHost.cmake in script mode (cmake -P) as a Windows host and as a Linux host, with the release's
address pointed at a file that is not there, so no network is used. Set DXC_FETCH_TEST_CMAKE_DIR to another
copy of the cmake folder (for example the one of an older revision) to see which cases it fails on.
"""

import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import unittest
import zipfile
from pathlib import Path

CMAKE_DIR = Path(os.environ.get("DXC_FETCH_TEST_CMAKE_DIR") or Path(__file__).resolve().parents[1])
FILES = ("FetchDxcHost.cmake", "FetchDxcLinux.cmake", "DxcFetchPolicy.cmake", "ReadDeps.cmake", "deps.json")
BUNDLED_TOOL = "bundled-dxc"

WINDOWS = """set(CMAKE_HOST_WIN32 TRUE)
set(CMAKE_HOST_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_HOST_SYSTEM_PROCESSOR AMD64)
"""
LINUX = """set(CMAKE_HOST_WIN32 FALSE)
set(CMAKE_HOST_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_HOST_SYSTEM_PROCESSOR x86_64)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
"""


class DxcFetchFailureTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="dxc fetch ")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / "cmake").mkdir()
        for name in FILES:
            if (CMAKE_DIR / name).exists():
                shutil.copyfile(CMAKE_DIR / name, self.root / "cmake" / name)
        self.deps = json.loads((self.root / "cmake" / "deps.json").read_text(encoding="utf-8"))
        # The release's addresses are files that do not exist: a download fails the way an offline one does.
        self.windows_url = (self.root / "offline" / "dxc.zip").as_uri()
        self.linux_url = (self.root / "offline" / "linux_dxc.tar.gz").as_uri()
        self.deps["kits"]["dxc_host"]["url"] = self.windows_url
        self.deps["local_kits"]["dxc_linux"]["url"] = self.linux_url
        self.write_deps()
        # What the submodule has: the bundled runtime library the Linux build falls back to.
        bundled_lib = self.root / "thirdparty/dxc-bin/lib/x64/libdxcompiler.so"
        bundled_lib.parent.mkdir(parents=True)
        bundled_lib.touch()
        self.bundled_lib = bundled_lib.as_posix()

    def write_deps(self):
        (self.root / "cmake" / "deps.json").write_text(json.dumps(self.deps), encoding="utf-8")

    def configure(self, host, *definitions):
        """Includes FetchDxcHost.cmake as `host` would; returns the process and what it selected."""
        build = self.root / "build"
        selected = self.root / "selected.txt"
        selected.unlink(missing_ok=True)
        script = self.root / "check.cmake"
        script.write_text(
            host
            + f'set(CMAKE_BINARY_DIR "{build.as_posix()}")\n'
            + f'set(CMAKE_CURRENT_SOURCE_DIR "{self.root.as_posix()}")\n'
            + f'set(DIRECTX_DXC_TOOL "{BUNDLED_TOOL}")\n'
            + f'include("{(self.root / "cmake" / "FetchDxcHost.cmake").as_posix()}")\n'
            + f'file(WRITE "{selected.as_posix()}" "${{LARECOMP_DXC_HOST_TOOL}}|${{LARECOMP_DXC_LINUX_LIB}}")\n',
            encoding="utf-8",
        )
        result = subprocess.run(
            ["cmake", *definitions, "-P", str(script)], capture_output=True, text=True, check=False, cwd=self.root
        )
        chosen = selected.read_text(encoding="utf-8") if selected.exists() else None
        return result, chosen

    def assert_stops(self, result, chosen, url):
        self.assertNotEqual(result.returncode, 0, "the configure went on after the download failed")
        self.assertIsNone(chosen, "a compiler was selected after the download failed")
        message = " ".join(result.stderr.split())
        self.assertIn(url, message, "the message does not name the address")
        self.assertIn("run the build again", message)
        self.assertIn("LARECOMP_DXC_ALLOW_BUNDLED", message, "the message does not name the developer option")

    def assert_falls_back(self, result, url):
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(url, " ".join(result.stderr.split()), "the warning does not name the address")

    def test_windows_failed_download_stops_the_configure(self):
        result, chosen = self.configure(WINDOWS)
        self.assert_stops(result, chosen, self.windows_url)

    def test_windows_developer_option_uses_the_bundled_compiler(self):
        result, chosen = self.configure(WINDOWS, "-DLARECOMP_DXC_ALLOW_BUNDLED=ON")
        self.assert_falls_back(result, self.windows_url)
        self.assertEqual(chosen.split("|")[0], BUNDLED_TOOL)

    def test_windows_fetch_switched_off_uses_the_bundled_compiler(self):
        result, chosen = self.configure(WINDOWS, "-DLARECOMP_DXC_HOST_FETCH=OFF")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(chosen.split("|")[0], BUNDLED_TOOL)

    def test_windows_archive_that_is_there_is_not_refused(self):
        kit = self.deps["kits"]["dxc_host"]
        archive = self.root / "dxc.zip"
        with zipfile.ZipFile(archive, "w") as zip_file:
            for member in kit["files"]:
                zip_file.writestr(member["path"], b"fixture\n")
                member["sha256"] = hashlib.sha256(b"fixture\n").hexdigest()
            zip_file.writestr("LICENSE-LLVM.txt", b"fixture licence\n")
        kit["zip_sha256"] = hashlib.sha256(archive.read_bytes()).hexdigest()
        kit["zip_size"] = archive.stat().st_size
        self.write_deps()
        result, chosen = self.configure(WINDOWS, f"-DLARECOMP_DXC_HOST_ARCHIVE={archive.as_posix()}")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(chosen.split("|")[0].endswith("/_deps/dxc-host-" + kit["version"] + "/bin/x64/dxc.exe"), chosen)

    def test_linux_failed_download_stops_the_configure(self):
        result, chosen = self.configure(LINUX)
        self.assert_stops(result, chosen, self.linux_url)

    def test_linux_developer_option_uses_the_bundled_compiler(self):
        result, chosen = self.configure(LINUX, "-DLARECOMP_DXC_ALLOW_BUNDLED=ON")
        self.assert_falls_back(result, self.linux_url)
        tool, lib = chosen.split("|")
        self.assertEqual(tool, BUNDLED_TOOL)
        self.assertEqual(lib, self.bundled_lib)

    def test_linux_fetch_switched_off_uses_the_bundled_compiler(self):
        result, chosen = self.configure(LINUX, "-DLARECOMP_DXC_LINUX_FETCH=OFF")
        self.assertEqual(result.returncode, 0, result.stderr)
        tool, lib = chosen.split("|")
        self.assertEqual(tool, BUNDLED_TOOL)
        self.assertEqual(lib, self.bundled_lib)


if __name__ == "__main__":
    unittest.main()

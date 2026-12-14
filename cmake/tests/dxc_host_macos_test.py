#!/usr/bin/env python3
"""Exercise host compiler selection without a Mac or a DXC installation."""

import subprocess
import tempfile
import unittest
from pathlib import Path

MODULE = Path(__file__).resolve().parents[1] / "FetchDxcHost.cmake"


class MacHostCompilerTest(unittest.TestCase):
    def run_case(self, *, library=True, host="Darwin", explicit=""):
        with tempfile.TemporaryDirectory(prefix="dxc host ") as temp:
            root = Path(temp)
            bundled = root / "bundled" / "dxc-macos"
            bundled.parent.mkdir()
            bundled.touch()
            library_path = root / "setup build" / "libdxcompiler.dylib"
            library_path.parent.mkdir()
            if library:
                library_path.touch()
            if explicit == "valid":
                (root / "custom" / "bin").mkdir(parents=True)
                (root / "custom" / "bin" / "dxc").touch()
                (root / "custom" / "lib").mkdir()
                (root / "custom" / "lib" / "libdxcompiler.dylib").touch()
            script = root / "check.cmake"
            script.write_text(
                f'''set(CMAKE_HOST_SYSTEM_NAME "{host}")
set(CMAKE_SYSTEM_NAME "{host}")
set(DIRECTX_DXC_TOOL "DYLD_LIBRARY_PATH=old" "{bundled.as_posix()}")
set(LARECOMP_DXC_MACOS_LIB "{library_path.as_posix()}")
set(LARECOMP_DXC_HOST_FETCH OFF)
'''
                + (f'set(LARECOMP_DXC_HOST_DIR "{root.as_posix()}/{"custom" if explicit == "valid" else "missing"}" CACHE PATH "")\n' if explicit else "")
                + f'''include("{MODULE.as_posix()}")
file(WRITE "{root.as_posix()}/selected.txt" "${{LARECOMP_DXC_HOST_TOOL}}")
''',
                encoding="utf-8",
            )
            result = subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True, check=False)
            selected = root / "selected.txt"
            return result, selected.read_text(encoding="utf-8") if selected.exists() else "", root

    def test_setup_library_is_used_with_bundled_frontend(self):
        result, selected, root = self.run_case()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(selected, f"DYLD_LIBRARY_PATH={root.as_posix()}/setup build;{root.as_posix()}/bundled/dxc-macos")

    def test_missing_setup_library_is_an_error(self):
        result, _, _ = self.run_case(library=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("existing libdxcompiler.dylib", result.stderr)

    def test_other_hosts_keep_the_fallback(self):
        result, selected, root = self.run_case(host="Other")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(selected, f"DYLD_LIBRARY_PATH=old;{root.as_posix()}/bundled/dxc-macos")

    def test_explicit_host_directory_keeps_precedence(self):
        result, selected, root = self.run_case(explicit="valid")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(selected, f"DYLD_LIBRARY_PATH={root.as_posix()}/custom/lib;{root.as_posix()}/custom/bin/dxc")

    def test_invalid_explicit_directory_is_an_error(self):
        result, _, _ = self.run_case(explicit="invalid")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("must contain bin/dxc", result.stderr)


if __name__ == "__main__":
    unittest.main()

"""Split the debug information off a small Windows program while another handle holds it, as a virus scanner does.

    python cmake/tests/split_debug_info_test.py --cxx <x86_64-w64-mingw32-clang++> --objcopy <llvm-objcopy> [--cmake <cmake>]
"""

import argparse
import ctypes
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / 'SplitDebugInfo.cmake'
TOOLS = argparse.Namespace()


class Hold:
    """A handle on the file for so many seconds (None: until the block ends). sharing 1 lets others read it, 0 lets nobody in."""

    def __init__(self, path, seconds=None, sharing=1):
        create = ctypes.windll.kernel32.CreateFileW
        create.restype = ctypes.c_void_p
        self.handle = create(str(path), 0x80000000, sharing, None, 3, 0, None)
        assert self.handle != ctypes.c_void_p(-1).value, ctypes.WinError()
        self.lock = threading.Lock()
        self.timer = None
        if seconds is not None:
            self.timer = threading.Timer(seconds, self.close)
            self.timer.start()

    def close(self):
        with self.lock:
            if self.handle is not None:
                ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(self.handle))
                self.handle = None

    def __enter__(self):
        return self

    def __exit__(self, *error):
        if self.timer:
            self.timer.cancel()
        self.close()


@unittest.skipUnless(sys.platform == 'win32', 'files are only held like this on Windows')
class SplitDebugInfoTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)
        source = self.folder / 'program.cpp'
        source.write_text('int main() { return 0; }\n', encoding='utf-8')
        self.built = self.folder / 'built.exe'
        subprocess.run([TOOLS.cxx, '-g', str(source), '-o', str(self.built)], check=True)
        self.exe = self.folder / 'program.exe'
        shutil.copyfile(self.built, self.exe)

    def split(self):
        return subprocess.run([TOOLS.cmake, f'-DOBJCOPY={TOOLS.objcopy}', f'-DEXE={self.exe.as_posix()}', '-P', str(SCRIPT)],
                              capture_output=True, text=True, check=False)

    def assert_split(self, result):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertLess(self.exe.stat().st_size, self.built.stat().st_size)
        self.assertIn(b'program.exe.debug', self.exe.read_bytes())
        self.assertTrue(Path(f'{self.exe}.debug').is_file())
        self.assertFalse(Path(f'{self.exe}.stripped').exists())
        subprocess.run([str(self.exe)], check=True)

    def test_a_file_nobody_holds(self):
        self.assert_split(self.split())

    def test_held_for_a_few_seconds(self):
        for sharing in (1, 0):
            with self.subTest(sharing=sharing):
                shutil.copyfile(self.built, self.exe)
                with Hold(self.exe, seconds=5, sharing=sharing):
                    result = self.split()
                self.assertIn('trying again', result.stdout)
                self.assert_split(result)

    def test_held_for_good(self):
        with Hold(self.exe):
            result = self.split()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(f'error: Could not write {self.exe.as_posix()}.', result.stderr)
        self.assertEqual(self.exe.read_bytes(), self.built.read_bytes())
        self.assertFalse(Path(f'{self.exe}.stripped').exists())


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx', default='x86_64-w64-mingw32-clang++')
    parser.add_argument('--objcopy', default='llvm-objcopy')
    parser.add_argument('--cmake', default='cmake')
    TOOLS, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])

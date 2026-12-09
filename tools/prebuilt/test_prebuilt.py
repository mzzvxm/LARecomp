import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest
import zipfile

from checks import check_closure, check_members, check_strings, compiled_dependencies, object_paths
from package import LICENSES, identity, write_package


class Fixture(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        self.source, self.build = self.root / 'source', self.root / 'build'
        self.source.mkdir()
        self.build.mkdir()
        self.archive = self.build / 'larecomp-public.a'
        self.obj = self.build / 'src/gpu/CMakeFiles/larecomp_gpu.dir/new_effect.cpp.obj'

    def test_members_follow_the_target(self):
        public = object_paths({self.obj}, self.build)
        check_members(public, [self.obj.name])
        with self.assertRaisesRegex(ValueError, 'extra'):
            check_members(public, [self.obj.name, 'private.obj'])
        for planted in (self.obj.with_name('temporal_dlss.cpp.obj'), self.build / 'generated/guest.cpp.obj'):
            with self.subTest(planted=planted), self.assertRaisesRegex(ValueError, 'public target set'):
                object_paths({self.obj, planted}, self.build)

    def test_closure_refuses_game_vendor_and_unlisted_roots(self):
        sdk = self.root / 'sdk'
        public = [self.obj, self.source / 'src/gpu/hlsl/pass.hlsl', sdk / 'include/rex/app.h']
        check_closure(public, self.source, self.build, [sdk])
        for planted in ('source/generated/guest.h', 'build/_deps/ffx/include/sdk.h', 'sdk/include/sl.h',
                        'sdk/include/NRD/unbranded.hpp',
                        'source/src/gpu/xess_d3d12.h', 'source/src/gpu/default.xex', 'elsewhere/include/a.h'):
            with self.subTest(planted=planted), self.assertRaisesRegex(ValueError, 'archive'):
                check_closure([*public, self.root / planted], self.source, self.build, [sdk])
        with self.assertRaisesRegex(ValueError, 'not tracked'):
            check_closure([*public, self.source / 'src/copy_of_adapter.h'], self.source, self.build, [sdk],
                          tracked={public[1]})

    def test_compiler_dep_log_checks_new_headers(self):
        vendor = self.root / 'external/include/adapter.h'
        objects = {self.obj}
        heading = f'{self.obj.relative_to(self.build).as_posix()}: #deps 1, deps mtime 0 '
        log = f'{heading}(VALID)\n    {vendor.as_posix()}\n'
        inputs = list(compiled_dependencies(log, self.build, objects))
        with self.assertRaisesRegex(ValueError, 'outside the public closure'):
            check_closure(inputs, self.source, self.build, [])
        with self.assertRaisesRegex(ValueError, 'lack current compiler dependency'):
            list(compiled_dependencies(log.replace('(VALID)', '(STALE)'), self.build, objects))

    def test_strings_find_paths_across_a_read_boundary(self):
        needle = self.source.as_posix().replace('/', '\\').encode('utf-16le')
        self.archive.write_bytes(b'archive member')
        check_strings(self.archive, [self.source])
        self.archive.write_bytes(b' ' * (1024 * 1024 - 3) + needle)
        with self.assertRaisesRegex(ValueError, 'embeds an absolute path'):
            check_strings(self.archive, [self.source])

    def package_key(self, toolchain):
        platform = 'linux' if toolchain == 'linux-kit-5' else 'windows'
        key = dict(commit='1' * 40, sdk_commit='2' * 40, defines=['FEATURE'], cpu_level='baseline',
                   toolchain=toolchain, format=1, os=platform)
        (self.build / 'prebuilt-key.json').write_text(json.dumps(key), encoding='utf-8')
        self.archive.write_bytes(b'public code')
        for file in LICENSES:
            path = self.source / file
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(file, encoding='utf-8')
        return key

    def assert_manifest(self, data, key):
        manifest = json.loads(data)
        self.assertEqual({name: manifest.pop(name) for name in key}, key)
        self.assertEqual(identity(key), identity(dict(reversed(list(key.items())))))
        self.assertEqual(manifest.pop('sha256'), hashlib.sha256(self.archive.read_bytes()).hexdigest())
        self.assertEqual(manifest.pop('size'), self.archive.stat().st_size)
        self.assertEqual(manifest['runner'], {'image': 'runner', 'version': '42'})
        self.assertEqual(set(manifest), {'runner'})

    def test_windows_package_and_missing_licence(self):
        key = self.package_key('llvm-mingw-20250709')
        output = self.root / 'packages'
        asset = write_package(self.source, self.build, output, 'runner', '42')
        self.assertEqual(asset.name, 'larecomp-code-111111111111-windows-x86_64-baseline.zip')
        with zipfile.ZipFile(asset) as zip:
            self.assertEqual(len(zip.namelist()), len(LICENSES) + 2)
            self.assert_manifest(zip.read('manifest.json'), key)
            self.assertEqual(zip.read('larecomp-public.a'), self.archive.read_bytes())
            self.assertIn('LICENSES/LICENSE', zip.namelist())
        (self.source / 'LICENSE').unlink()
        with self.assertRaisesRegex(ValueError, 'licence file'):
            write_package(self.source, self.build, output, 'runner', '42')

    @unittest.skipUnless(shutil.which('brotli'), 'Brotli CLI is exercised on Linux')
    def test_linux_package(self):
        key = self.package_key('linux-kit-5')
        asset = write_package(self.source, self.build, self.root / 'packages', 'runner', '42')
        self.assertEqual(asset.name, 'larecomp-code-111111111111-linux-x86_64-baseline.tar.br')
        tar = self.root / 'package.tar'
        subprocess.run(['brotli', '-d', '-o', tar, asset], check=True)
        with tarfile.open(tar) as bundle:
            self.assertTrue(all(member.isfile() for member in bundle))
            self.assertIn('LICENSES/ffx-fsr1/LICENSE.txt', bundle.getnames())
            self.assert_manifest(bundle.extractfile('manifest.json').read(), key)

if __name__ == '__main__':
    unittest.main()

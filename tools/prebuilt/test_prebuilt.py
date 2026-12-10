import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from argparse import Namespace
from pathlib import Path
from unittest.mock import patch

import build
import checks
from checks import (
    check_archive,
    check_closure,
    check_commit_headers,
    check_members,
    check_strings,
    check_tracked_headers,
    compiled_dependencies,
    object_paths,
    vendor_hashes,
)
from package import LICENSES, identity, write_package

PREBUILT_MODULE = Path(__file__).resolve().parents[2] / 'cmake/PrebuiltArchive.cmake'


class Fixture(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        self.source, self.build = self.root / 'source', self.root / 'build'
        self.source.mkdir()
        self.build.mkdir()
        (self.source / 'cmake').mkdir()
        (self.source / 'cmake/deps.json').write_text('{"kits": {}, "local_kits": {}}', encoding='utf-8')
        self.archive = self.build / 'larecomp-public.a'
        self.obj = self.build / 'src/gpu/CMakeFiles/larecomp_gpu.dir/new_effect.cpp.obj'

    def test_members_follow_the_target(self):
        public = object_paths({self.obj}, self.build)
        check_members(public, [self.obj.name])
        with self.assertRaisesRegex(ValueError, 'extra'):
            check_members(public, [self.obj.name, 'private.obj'])
        for planted in (self.obj.with_name('temporal_dlss.cpp.obj'), self.build / 'generated/guest.cpp.obj'):
            with self.subTest(planted=planted), self.assertRaisesRegex(ValueError, 'public target set'):
                object_paths({self.obj, planted}, self.build, {'temporal_dlss.cpp'})

    def test_archive_check_reads_the_cmake_registry_and_compiler_inputs(self):
        registry = self.build / 'prebuilt-local-sources.txt'
        registry.write_text('src/gpu/private_adapter.cpp\n', encoding='utf-8')
        self.archive.write_bytes(b'public code')
        args = Namespace(source=self.source, build=self.build, ninja='ninja', ar='ar',
                         input_root=[], path_root=[])
        for obj, deps, reason in (
            (self.obj.with_name('private_adapter.cpp.obj'), '', 'outside the public target set'),
            (self.obj, '    ../source/src/gpu/vendor/nvapi.h\n', 'local-only input'),
        ):
            relative = obj.relative_to(self.build).as_posix()
            records = f'{relative}: #deps 1, deps mtime 0 (VALID)\n{deps}'
            with patch('checks.output', side_effect=[relative, obj.name, records]), self.assertRaisesRegex(ValueError, reason):
                check_archive(args)
        relative = self.obj.relative_to(self.build).as_posix()
        args.path_root = [self.root / 'toolchain']
        self.archive.write_bytes(args.path_root[0].as_posix().encode('utf-8'))
        with (patch('checks.output', side_effect=[relative, self.obj.name, f'{relative}: #deps 0, mtime 0 (VALID)']),
              self.assertRaisesRegex(ValueError, 'embeds an absolute path')):
            check_archive(args)

    @unittest.skipUnless(shutil.which('cmake'), 'CMake is required for the source partition test')
    def test_a_new_inactive_kit_source_must_be_classified_in_both_modes(self):
        gpu = (PREBUILT_MODULE.parents[1] / 'src/gpu/CMakeLists.txt').read_text(encoding='utf-8')
        marker = '# END KIT SOURCES'
        self.assertIn(marker, gpu)
        changed = gpu.replace(marker, 'if(LARECOMP_FFX_KIT)\n'
                              '  Target_Sources(\n    larecomp_gpu PRIVATE temporal_XYZ.cpp\n  )\n'
                              f'endif()\n{marker}', 1)
        fixture = self.source / 'renderer.cmake'
        (self.source / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.25)\nproject(Partition NONE)\n'
            f'include("{PREBUILT_MODULE.as_posix()}")\n'
            'if(LARECOMP_PUBLIC_ARCHIVE_ONLY OR LARECOMP_PUBLIC_ARCHIVE)\n'
            '  larecomp_check_kit_sources("${CMAKE_CURRENT_SOURCE_DIR}/renderer.cmake")\nendif()\n',
            encoding='utf-8')
        for mode in ('-DLARECOMP_PUBLIC_ARCHIVE_ONLY=ON', '-DLARECOMP_PUBLIC_ARCHIVE=archive.a'):
            with self.subTest(mode=mode):
                command = ['cmake', '-S', self.source, '-B', self.build / mode[2:].split('=')[0], mode]
                fixture.write_text(gpu, encoding='utf-8')
                subprocess.run(command, check=True, capture_output=True, text=True)
                fixture.write_text(changed, encoding='utf-8')
                planted = subprocess.run(command, check=False, capture_output=True, text=True)
                self.assertNotEqual(planted.returncode, 0)
                self.assertIn('Renderer kit source src/gpu/temporal_XYZ.cpp must be listed as local', planted.stderr)

    @unittest.skipUnless(shutil.which('cmake'), 'CMake is required for the archive member test')
    def test_consumer_requires_a_member_for_each_public_translation_unit(self):
        (self.source / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.25)\nproject(Partition NONE)\n'
            f'include("{PREBUILT_MODULE.as_posix()}")\n'
            'set_property(GLOBAL PROPERTY LARECOMP_PREBUILT_MEMBERS existing.cpp.obj)\n'
            'larecomp_partition_sources(larecomp kept src/mc_engine/hooks/race_line.cpp existing.cpp ${planted})\n'
            'if(NOT kept STREQUAL "src/mc_engine/hooks/race_line.cpp")\n'
            '  message(FATAL_ERROR "Incorrect local source set: ${kept}")\nendif()\n',
            encoding='utf-8')
        command = ['cmake', '-S', self.source, '-B', self.build, '-DLARECOMP_PUBLIC_ARCHIVE=archive.a']
        subprocess.run(command, check=True, capture_output=True, text=True)
        rejected = subprocess.run([*command, '-Dplanted=missing.cpp'], check=False, capture_output=True, text=True)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn('Prebuilt source missing.cpp is neither an archive member nor listed as', rejected.stderr)

    def test_closure_refuses_game_vendor_and_unlisted_roots(self):
        sdk = self.root / 'sdk'
        public = [self.obj, self.source / 'src/gpu/hlsl/pass.hlsl', sdk / 'include/rex/app.h']
        check_closure(public, self.source, self.build, [sdk])
        for planted in ('source/generated/guest.h', 'build/_deps/ffx/include/sdk.h',
                        'sdk/include/NRD/unbranded.hpp', 'source/src/gpu/default.xex',
                        'elsewhere/include/a.h'):
            with self.subTest(planted=planted), self.assertRaisesRegex(ValueError, 'archive'):
                check_closure([*public, self.root / planted], self.source, self.build, [sdk])
        with self.assertRaisesRegex(ValueError, 'not tracked'):
            check_closure([*public, self.source / 'src/copy_of_adapter.h'], self.source, self.build, [sdk],
                          tracked={public[1]})

    def test_closure_accepts_the_projects_own_xess_headers(self):
        sdk = self.root / 'sdk'
        for name in ('xess_frame_inputs.h', 'xess_frame_rules.h', 'xess_vulkan_features.h',
                     'xess_new_project_header.h', 'xess_sr_policy.h', 'xess_menu_facts.h', 'sl.h', 'nrd.h'):
            with self.subTest(name=name):
                check_closure([self.obj, self.source / 'src/gpu' / name], self.source, self.build, [sdk])

    def test_vendor_paths_and_identical_headers_are_refused_without_name_rules(self):
        kit = self.root / 'kit'
        kit.mkdir()
        header = kit / 'unbranded.h'
        header.write_bytes(b'vendor header contents')
        (self.source / 'src').mkdir()
        copy = self.source / 'src/copied.h'
        copy.write_bytes(header.read_bytes())
        project = self.source / 'src/xess_d3d12.h'
        project.write_bytes(b'our own unrelated header')
        hashes = vendor_hashes(self.source, [kit])
        check_closure([project], self.source, self.build, [], hashes=hashes, vendor_roots=[kit])
        for path in (header, copy):
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, 'vendor'):
                check_closure([path], self.source, self.build, [kit], hashes=hashes, vendor_roots=[kit])

        unusual = kit / 'unbranded.data'
        unusual.write_bytes(b'nonstandard vendor header')
        renamed = self.source / 'src/include.data'
        renamed.write_bytes(unusual.read_bytes())
        hashes = vendor_hashes(self.source, [kit])
        with self.assertRaisesRegex(ValueError, 'vendor'):
            check_closure([renamed], self.source, self.build, [], hashes=hashes, dependencies={renamed})

    def test_tracked_vendor_copy_fails_before_the_build(self):
        header = self.source / 'new_header.h'
        header.write_bytes(b'pinned vendor header')
        digest = hashlib.sha256(header.read_bytes()).hexdigest()
        manifest = {'kits': {'example': {'files': [{'path': 'include/vendor.h', 'sha256': digest}]}},
                    'local_kits': {}}
        (self.source / 'cmake/deps.json').write_text(json.dumps(manifest), encoding='utf-8')
        with patch('checks.output', return_value='new_header.h\0'), self.assertRaisesRegex(ValueError, 'vendor'):
            check_tracked_headers(self.source, vendor_hashes(self.source))
        header.write_bytes(b'our own header')
        with patch('checks.output', return_value='new_header.h\0'):
            check_tracked_headers(self.source, vendor_hashes(self.source))

    def test_builder_checks_headers_before_provisioning_or_compiling(self):
        with (patch.object(sys, 'argv', ['build.py', '--platform', 'windows', '--cpu', 'x86-64-v3',
                                       '--work', str(self.root)]),
              patch('build.vendor_hashes', return_value={'digest'}),
              patch('build.check_tracked_headers', side_effect=ValueError('vendor header')),
              patch('build.provision') as provision, patch('build.archive_build') as archive_build,
              self.assertRaisesRegex(ValueError, 'vendor header')):
            build.main()
        provision.assert_not_called()
        archive_build.assert_not_called()

    def test_commit_preflight_uses_supplied_vendor_roots(self):
        kit = self.root / 'kit'
        kit.mkdir()
        (kit / 'header.unusual').write_bytes(b'vendor')
        argv = ['checks.py', '--source', str(self.source), '--scan-commit', '123', '--vendor-root', str(kit)]
        manifest = json.dumps({'kits': {}, 'local_kits': {}})
        with (patch.object(sys, 'argv', argv), patch('checks.output', return_value=manifest),
              patch('checks.check_commit_headers') as scan):
            self.assertEqual(checks.main(), 0)
        self.assertIn(hashlib.sha256(b'vendor').hexdigest(), scan.call_args.args[2])

    def test_invalid_pinned_header_digest_fails_closed(self):
        bad = {'kits': {'example': {'files': [{'path': 'kit.h', 'sha256': 'bad'}]}}, 'local_kits': {}}
        (self.source / 'cmake/deps.json').write_text(json.dumps(bad), encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'invalid vendor header digest'):
            vendor_hashes(self.source)

    def test_commit_scan_uses_frozen_bytes_and_accepts_project_names(self):
        header = self.source / 'xess_project.data'
        header.write_bytes(b'vendor bytes')
        empty_config = self.root / 'empty-gitconfig'
        empty_config.touch()
        env = {**os.environ, 'GIT_CONFIG_NOSYSTEM': '1', 'GIT_CONFIG_GLOBAL': str(empty_config),
               'GIT_CONFIG_COUNT': '0'}
        def git(*args):
            return subprocess.check_output(['git', '-C', str(self.source), *args], env=env, timeout=15)
        git('init')
        git('add', 'xess_project.data')
        git('-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
            'commit', '-m', 'fixture')
        commit = git('rev-parse', 'HEAD').decode().strip()
        hashes = {hashlib.sha256(b'vendor bytes').hexdigest()}
        header.write_bytes(b'different working tree bytes')
        with patch.dict(os.environ, env), self.assertRaisesRegex(ValueError, 'vendor header'):
            check_commit_headers(self.source, commit, hashes)
        with patch.dict(os.environ, env):
            check_commit_headers(self.source, commit, {hashlib.sha256(b'other bytes').hexdigest()})

    def test_commit_scan_reads_pinned_submodule_objects(self):
        submodule = self.source / 'submodule'
        submodule.mkdir()
        config = self.root / 'empty-gitconfig'
        config.touch()
        env = {**os.environ, 'GIT_CONFIG_NOSYSTEM': '1', 'GIT_CONFIG_GLOBAL': str(config),
               'GIT_CONFIG_COUNT': '0'}
        def git(repo, *args):
            return subprocess.check_output(['git', '-C', str(repo), *args], env=env, timeout=15)
        git(self.source, 'init', '--initial-branch=main')
        git(submodule, 'init', '--initial-branch=main')
        (submodule / 'sdk.hpp').write_bytes(b'kit bytes')
        git(submodule, 'add', 'sdk.hpp')
        git(submodule, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
            'commit', '-m', 'vendor')
        pin = git(submodule, 'rev-parse', 'HEAD').decode().strip()
        git(self.source, 'update-index', '--add', '--cacheinfo', f'160000,{pin},submodule')
        git(self.source, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
            'commit', '-m', 'pin')
        commit = git(self.source, 'rev-parse', 'HEAD').decode().strip()
        (submodule / 'sdk.hpp').write_bytes(b'changed checkout')
        with patch.dict(os.environ, env), self.assertRaisesRegex(ValueError, 'submodule/sdk.hpp'):
            check_commit_headers(self.source, commit, {hashlib.sha256(b'kit bytes').hexdigest()})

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
        key = {'commit': '1' * 40, 'sdk_commit': '2' * 40, 'defines': ['FEATURE'], 'cpu_level': 'baseline',
               'toolchain': toolchain, 'format': 1, 'os': platform}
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
            self.assertIn('LICENSES/LAR-RXSDK-LICENSE.txt', zip.namelist())
        first_bytes = asset.read_bytes()
        os.utime(self.archive, (1700000000, 1700000000))
        self.assertEqual(write_package(self.source, self.build, output, 'runner', '42').read_bytes(), first_bytes)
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
            self.assertTrue(all(member.mtime == member.uid == member.gid == 0 for member in bundle))
            self.assertIn('LICENSES/ffx-fsr1/LICENSE.txt', bundle.getnames())
            self.assertIn('LICENSES/LAR-RXSDK-LICENSE.txt', bundle.getnames())
            self.assert_manifest(bundle.extractfile('manifest.json').read(), key)
        first_bytes = asset.read_bytes()
        os.utime(self.archive, (1700000000, 1700000000))
        repeated = write_package(self.source, self.build, asset.parent, 'runner', '42')
        self.assertEqual(repeated.read_bytes(), first_bytes)

if __name__ == '__main__':
    unittest.main()

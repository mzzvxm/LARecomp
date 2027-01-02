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
        manifest = {'kits': {'kit': {'files': [{'path': 'kit.h', 'sha256': '1' * 64}]}}, 'local_kits': {}}
        (self.source / 'cmake/deps.json').write_text(json.dumps(manifest), encoding='utf-8')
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
        args = Namespace(source=self.source, build=self.build, ninja='ninja', ar='ar', llvm_dis='llvm-dis',
                         input_root=[], path_root=[])
        for obj, deps, reason in (
            (self.obj.with_name('private_adapter.cpp.obj'), '', 'outside the public target set'),
            (self.obj, '    ../source/src/gpu/vendor/nvapi.h\n', 'local-only input'),
        ):
            relative = obj.relative_to(self.build).as_posix()
            records = f'{relative}: #deps 1, deps mtime 0 (VALID)\n{deps}'
            with patch('checks.output', side_effect=[relative, obj.name, records, '']), self.assertRaisesRegex(ValueError, reason):
                check_archive(args)
        relative = self.obj.relative_to(self.build).as_posix()
        args.path_root = [self.root / 'toolchain']
        self.archive.write_bytes(args.path_root[0].as_posix().encode('utf-8'))
        with (patch('checks.output', side_effect=[relative, self.obj.name, f'{relative}: #deps 0, mtime 0 (VALID)', '']),
              self.assertRaisesRegex(ValueError, 'embeds an absolute path')):
            check_archive(args)

    def test_archive_check_passes_vendor_hashes_roots_and_compiler_dependencies(self):
        (self.build / 'prebuilt-local-sources.txt').write_text('private.cpp\n', encoding='utf-8')
        self.archive.write_bytes(b'archive')
        relative = self.obj.relative_to(self.build).as_posix()
        sdk = self.root / 'sdk'
        sdk.mkdir()
        header = sdk / 'header.data'
        header.write_bytes(b'vendor bytes')
        args = Namespace(source=self.source, build=self.build, ninja='ninja', ar='ar', llvm_dis='llvm-dis',
                         input_root=[sdk], path_root=[], vendor_root=[sdk])
        records = f'{relative}: #deps 1, deps mtime 0 (VALID)\n    {header.as_posix()}\n'
        with patch('checks.output', side_effect=[relative, self.obj.name, records, '']), \
                self.assertRaisesRegex(ValueError, 'vendor input'):
            check_archive(args)
        (self.source / 'src').mkdir()
        copy = self.source / 'src/copied.data'
        copy.write_bytes(header.read_bytes())
        records = f'{relative}: #deps 1, deps mtime 0 (VALID)\n    {copy.as_posix()}\n'
        with patch('checks.output', side_effect=[relative, self.obj.name, records, '']), \
                self.assertRaisesRegex(ValueError, 'vendor header'):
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
                header = self.source / 'src/gpu' / name
                check_closure([self.obj, header], self.source, self.build, [sdk], tracked={header})

    def test_vendor_name_policy_in_every_input_location(self):
        names = ('ffx_api.h', 'xess_other.hpp', 'sl_dlss.h', 'nvsdk_ngx.h', 'nrddescs.h',
                 'sl.h', 'nrd.h', 'nrd.hlsli', 'nvapi.h')
        for name in names:
            project = self.source / 'src/gpu' / name
            with self.subTest(name=name, location='tracked project'):
                check_closure([project], self.source, self.build, [], tracked={project})
            for location, path, tracked in (
                ('thirdparty', self.source / 'thirdparty/library' / name, None),
                ('vendor subfolder', self.source / 'src/gpu/vendor' / name, None),
                ('kit', self.root / 'sdk/include' / name, None),
                ('untracked project', project, set()),
            ):
                with self.subTest(name=name, location=location), self.assertRaisesRegex(ValueError, 'local-only'):
                    check_closure([path], self.source, self.build, [self.root / 'sdk'], tracked=tracked)

    def test_preflight_names_and_local_only_vendor_headers(self):
        names = ('ffx_api.h', 'xess_other.hpp', 'sl_dlss.h', 'nvsdk_ngx.h', 'nrddescs.h',
                 'sl.h', 'nrd.h', 'nrd.hlsli', 'nvapi.h')
        for name in names:
            with self.subTest(name=name, location='project'):
                scan = checks.NameScan(set())
                scan.add(f'src/gpu/{name}', b'project')
                scan.check()
            for location in ('thirdparty/library', 'src/gpu/vendor'):
                with self.subTest(name=name, location=location):
                    scan = checks.NameScan(set())
                    scan.add(f'{location}/{name}', b'vendor')
                    with self.assertRaisesRegex(ValueError, 'local-only'):
                        scan.check()
        local = 'src/gpu/local.cpp'
        scan = checks.NameScan({local})
        scan.add('thirdparty/library/ffx_api.h', b'vendor')
        scan.add(local, b'#include "ffx_api.h"\n')
        scan.check()
        scan.add('src/public.cpp', b'#include "ffx_api.h"\n')
        with self.assertRaisesRegex(ValueError, 'local-only'):
            scan.check()

    def test_pinned_vendor_bytes_are_refused_inside_tracked_project_source(self):
        path = self.source / 'src/gpu/project.h'
        path.parent.mkdir(parents=True)
        path.write_bytes(b'vendor content')
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        with self.assertRaisesRegex(ValueError, 'vendor header'):
            check_closure([path], self.source, self.build, [], tracked={path}, hashes={digest})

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
        check_closure([project], self.source, self.build, [], tracked={project}, hashes=hashes, vendor_roots=[kit])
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

    def test_converted_line_endings_are_refused(self):
        kept = 'i/lf    w/lf    attr/                 \tsrc/a.h\0i/crlf  w/crlf  attr/                 \tb.txt\0'
        with patch('checks.output', return_value=kept):
            checks.check_line_endings(self.source)
        changed = kept + 'i/lf    w/crlf  attr/                 \tsrc/with space.h\0'
        with (patch('checks.output', return_value=changed),
              self.assertRaisesRegex(ValueError, '1 files .* src/with space.h')):
            checks.check_line_endings(self.source)

    def test_builder_checks_headers_before_provisioning_or_compiling(self):
        with (patch.object(sys, 'argv', ['build.py', '--platform', 'windows', '--cpu', 'x86-64-v3',
                                       '--work', str(self.root)]),
              patch('build.check_line_endings'), patch('build.vendor_hashes', return_value={'digest'}),
              patch('build.check_tracked_headers', side_effect=ValueError('vendor header')),
              patch('build.provision') as provision, patch('build.archive_build') as archive_build,
              self.assertRaisesRegex(ValueError, 'vendor header')):
            build.main()
        provision.assert_not_called()
        archive_build.assert_not_called()

    def test_builder_accepts_x86_64_v4(self):
        with (patch.object(sys, 'argv', ['build.py', '--platform', 'windows', '--cpu', 'x86-64-v4',
                                        '--work', str(self.root)]),
              patch.dict(os.environ, {'ImageOS': 'windows', 'ImageVersion': 'fixture',
                                      'GITHUB_REPOSITORY': 'mzzvxm/LARecomp'}, clear=True),
              patch('build.check_line_endings'), patch('build.vendor_hashes', return_value={}),
              patch('build.check_tracked_headers'),
              patch('build.provision'),
              patch('build.archive_build') as archive_build,
              patch('build.write_package', return_value=self.root / 'package.zip')):
            build.main()
        self.assertEqual(archive_build.call_args.args[4], 'x86-64-v4')

    def test_commit_preflight_uses_supplied_vendor_roots(self):
        kit = self.root / 'kit'
        kit.mkdir()
        (kit / 'header.unusual').write_bytes(b'vendor')
        argv = ['checks.py', '--source', str(self.source), '--scan-commit', '123', '--vendor-root', str(kit)]
        manifest = (self.source / 'cmake/deps.json').read_text(encoding='utf-8')
        with (patch.object(sys, 'argv', argv), patch('checks.output', return_value=manifest),
              patch('checks.check_commit_headers') as scan):
            self.assertEqual(checks.main(), 0)
        self.assertIn(hashlib.sha256(b'vendor').hexdigest(), scan.call_args.args[2])

    def test_invalid_pinned_header_digest_fails_closed(self):
        bad = {'kits': {'example': {'files': [{'path': 'kit.h', 'sha256': 'bad'}]}}, 'local_kits': {}}
        (self.source / 'cmake/deps.json').write_text(json.dumps(bad), encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'invalid vendor header digest'):
            vendor_hashes(self.source)

    def test_empty_vendor_manifest_fails_closed(self):
        for files in ([], [{'path': 'LICENSE', 'sha256': '1' * 64}]):
            with self.subTest(files=files):
                manifest = {'kits': {'kit': {'files': files}}, 'local_kits': {}}
                (self.source / 'cmake/deps.json').write_text(json.dumps(manifest), encoding='utf-8')
                with self.assertRaisesRegex(ValueError, 'no digests'):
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

    def test_commit_scan_checks_vendor_names_but_allows_project_names(self):
        config = self.root / 'empty-gitconfig'
        config.touch()
        env = {**os.environ, 'GIT_CONFIG_NOSYSTEM': '1', 'GIT_CONFIG_GLOBAL': str(config),
               'GIT_CONFIG_COUNT': '0'}
        def git(*args):
            return subprocess.check_output(['git', '-C', str(self.source), *args], env=env, timeout=15)
        git('init', '--initial-branch=main')
        for name in ('src/gpu/ffx_api.h', 'thirdparty/lib/ffx_api.h'):
            path = self.source / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'different project and vendor bytes')
        git('add', 'src', 'thirdparty')
        git('-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid', 'commit', '-m', 'both')
        first = git('rev-parse', 'HEAD').decode().strip()
        git('rm', 'thirdparty/lib/ffx_api.h')
        git('-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid', 'commit', '-m', 'project')
        second = git('rev-parse', 'HEAD').decode().strip()
        with patch.dict(os.environ, env):
            with self.assertRaisesRegex(ValueError, 'thirdparty/lib/ffx_api.h'):
                check_commit_headers(self.source, first, {'1' * 64})
            check_commit_headers(self.source, second, {'1' * 64})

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

    def test_bitcode_member_disassembly_finds_absolute_paths(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0, stdout=b'; producer: https://github.com/llvm/llvm-project\n'
                                  b'source_filename = "../src/member.cpp"\n', stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

        def fake_leaking_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0, stdout=b'source_filename = "C:\\\\Users\\\\test-user\\\\toolchain.cpp"\n',
                stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_leaking_run), \
                self.assertRaisesRegex(ValueError, 'contains absolute path'):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_finds_linux_home_and_toolchain_paths(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        for path in ('/home/test-user/.cache/clang/member.cpp', '/opt/llvm/bin/clang'):
            def fake_run(command, cwd, path=path, **kwargs):
                if command[1] == 'xN':
                    (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                    return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
                return subprocess.CompletedProcess(
                    command, 0, stdout=f'source_filename = "{path}"\n'.encode(), stderr=b'')

            with patch('checks.subprocess.run', side_effect=fake_run), \
                    self.assertRaisesRegex(ValueError, 'contains absolute path'):
                checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_decodes_llvm_byte_escaped_paths(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        for text in (br'source_filename = "C:\5CUsers\5Ctest-user\5Ctoolchain.cpp"' + b'\n',
                     br'source_filename = "C:\5CUsers\5Ctest-user\5Ctoolchain.cpp\00\01\02\03\04\05\06\07\08"' + b'\n',
                     br'source_filename = "\2Fhome\2Ftest-user\2Ftoolchain.cpp"' + b'\n'):
            def fake_run(command, cwd, text=text, **kwargs):
                if command[1] == 'xN':
                    (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                    return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
                return subprocess.CompletedProcess(command, 0, stdout=text, stderr=b'')

            with patch('checks.subprocess.run', side_effect=fake_run), \
                    self.assertRaisesRegex(ValueError, 'contains absolute path'):
                checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_decodes_utf8_path_bytes(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')
        text = br'source_filename = "\2Fhome\2FJos\C3\A9\2Ftoolchain.cpp"' + b'\n'

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(command, 0, stdout=text, stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run), \
                self.assertRaisesRegex(ValueError, 'contains absolute path'):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_ignores_bitpacked_non_path_bytes(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')
        text = br'@.packed = c"/dgigd/\C2\BD\01{\C2\BD\02\04\08\06\07"' + b'\n'

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(command, 0, stdout=text, stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_ignores_binary_blob_with_path_like_bytes(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')
        text = br'@.shader = c"DXBC\2Fxi\2F\06A\00"' + b'\n'

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(command, 0, stdout=text, stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_native_archive_member_scans_printable_paths_without_disassembly(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        for data, leaks in ((b'\x7fELF\x00ordinary native member\x00', False),
                            (b'\x7fELF\x00/home/test-user/toolchain/clang\x00', True)):
            def fake_run(command, cwd, data=data, **kwargs):
                if command[1] != 'xN':
                    raise AssertionError('native archive member was sent to llvm-dis')
                (Path(cwd) / command[4]).write_bytes(data)
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')

            with patch('checks.subprocess.run', side_effect=fake_run):
                if leaks:
                    with self.assertRaisesRegex(ValueError, 'contains absolute path'):
                        checks.check_bitcode_paths(archive, ['native.o'], 'llvm-ar', 'llvm-dis')
                else:
                    checks.check_bitcode_paths(archive, ['native.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_ignores_drive_like_llvm_nul_escape(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0, stdout=br'@.str = c"Could not read the mods of %s:\00"' + b'\n', stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_allows_slash_command_token(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0, stdout=(b'@.str = c\"Use \x60/\x60 to dump every resource; 61%/51% matching, {:.1f}/255, '
                        b'/{}/{} formatting, and /* (psub pnorm) */ are ordinary text here.\\0A\"\\n'
                        b'@.blob = c\"opaque\\00\\01\\02\\03\\04\\05\\06\\07\\08\"\\n'
                        b'@.runtime = c\"/proc/\\00\"\\n'
                        b'@.runtime = c\"/proc/self/exe\\00\"\\n'
                        b'@.runtime = c\"/proc/self/maps\\00\"\\n'
                        b'@.runtime = c\"/tmp/larecomp-\\00\"\\n'
                        b'@.runtime = c\"/run/user/1000/discord-ipc-0\\00\"\\n'
                        b'@.runtime = c\"/sys/devices/cpu_core/cpus\\00\"\\n'
                        b'@.runtime = c\"/sys/devices/cpu_atom/cpus\\00\"\\n'
                        b'@.runtime = c\"/sys/fs/cgroup\\00\"\\n'
                        b'@.runtime = c\"/dev/urandom\\00\"\\n'
                        b'@.runtime = c\"/proc/meminfo\\00\"\\n'
                        b'@.runtime = c\"/bin/sh\\00\"\\n'
                        b'@.runtime = c\"/etc/machine-id\\00\"\\n'
                        b'@.runtime = c\"/dev/hidraw*,\\00\"\\n'
                        b'@.game_mount = c\"a:/archive/\\00\"\\n'),
                stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_the_linux_disk_list_is_allowed_and_nothing_under_it(self):
        checks.check_member_path_text('linux.cpp.o', '/sys/dev/block/')
        for path in ('/sys/dev/block/8:1', '/sys/dev/private/'):
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, 'absolute path'):
                checks.check_member_path_text('linux.cpp.o', path)

    def test_bitcode_path_match_distinguishes_unc_paths_from_llvm_escapes(self):
        self.assertIsNotNone(checks.ABSOLUTE_PATH.search(r'\\\\server\\share\\toolchain\\clang.exe'))
        for text in (r'\\t\00', r'\\n\00', r'\\r\00', r'\\22\00', r'/\\00\\00\\DC.\\/\\00', r'/-0-0/102030'):
            with self.subTest(text=text):
                self.assertIsNone(checks.ABSOLUTE_PATH.search(text))

    def test_bitcode_member_disassembly_allows_placeholder_rooted_app_paths(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0,
                stdout=(b'@.str = c"<exe>/music/*.mp3 and <exe>/cam_fields.txt. '
                        b'<mods>/ <mods>/<Mod>/textures_replace/ <game data>/strings '
                        b'%USERPROFILE%/Documents"\n'
                        b'@.mod = c"[mods] {}/files/{}: already shipped by another mod"\n'
                        b'@.mod = c"[mods] {}/rigs/{}: dynamic mod path"\n'), stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_allows_a_joined_folder_name(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def run_with(literal):
            def fake_run(command, cwd, **kwargs):
                if command[1] == 'xN':
                    (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                    return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
                return subprocess.CompletedProcess(command, 0, stdout=b'@.str = c"' + literal + b'\\00"\n', stderr=b'')
            with patch('checks.subprocess.run', side_effect=fake_run):
                checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

        run_with(b'/files/')
        for leaking in (b'/files/x', b'/home/test-user/', b'see /files/ here'):
            with self.subTest(literal=leaking):
                with self.assertRaisesRegex(ValueError, 'absolute path'):
                    run_with(leaking)

    def test_bitcode_member_disassembly_allows_dollar_rooted_game_paths(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0, stdout=b'@.str = c"relative path $/script_obj, next frame"\n', stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_allows_relative_api_routes(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0,
                stdout=b'@.path = private unnamed_addr constant [13 x i8] c"/identity/v1\\00"\n'
                       b'@.key_path = private unnamed_addr constant [20 x i8] c"/identity/v1/pubkey\\00"\n'
                       b'@.manifest_path = private unnamed_addr constant [15 x i8] c"/mods/manifest\\00"\n'
                       b'@.file_prefix = private unnamed_addr constant [12 x i8] c"/mods/file/\\00"\n'
                       b'@.rmr_path = private unnamed_addr constant [8 x i8] c"/rmr/v1\\00"\n'
                       b'@.lb_path = private unnamed_addr constant [7 x i8] c"/lb/v1\\00"\n'
                       b'@.code_path = private unnamed_addr constant [18 x i8] c"/api/game/v1/code\\00"\n'
                       b'@.names_path = private unnamed_addr constant [15 x i8] c"/account/names\\00"\n',
                stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_dollar_rooted_game_path_does_not_hide_host_path(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0,
                stdout=b'@.str = c"relative $/script_obj, /home/test-user/secret.cpp"\n', stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run), \
                self.assertRaisesRegex(ValueError, 'contains absolute path'):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'llvm-dis')

    def test_bitcode_member_disassembly_handles_duplicate_names(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')
        extracted = []

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                count, member = int(command[2]), command[4]
                self.assertEqual(member, 'shared.o')
                path = Path(cwd) / member
                path.write_bytes(b'BC\xc0\xde' + str(count).encode())
                extracted.append(path)
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            return subprocess.CompletedProcess(
                command, 0, stdout=b'source_filename = "relative.cpp"\n', stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run):
            checks.check_bitcode_paths(archive, ['shared.o', 'shared.o'], 'llvm-ar', 'llvm-dis')

        self.assertEqual(len(extracted), 2)
        self.assertNotEqual(extracted[0], extracted[1])

    def test_clang_bitcode_dump_finds_absolute_paths(self):
        archive = self.root / 'archive.a'
        archive.write_bytes(b'archive')

        def fake_run(command, cwd, **kwargs):
            if command[1] == 'xN':
                (Path(cwd) / command[4]).write_bytes(b'BC\xc0\xde')
                return subprocess.CompletedProcess(command, 0, stdout=b'', stderr=b'')
            self.assertEqual(command[1:5], ['-S', '-emit-llvm', '-x', 'ir'])
            return subprocess.CompletedProcess(
                command, 0, stdout=b'source_filename = "C:/Users/test-user/clang.exe"\n', stderr=b'')

        with patch('checks.subprocess.run', side_effect=fake_run), \
                self.assertRaisesRegex(ValueError, 'contains absolute path'):
            checks.check_bitcode_paths(archive, ['member.o'], 'llvm-ar', 'clang++.exe')

    def package_key(self, toolchain, cpu='baseline'):
        platform = 'linux' if toolchain == 'linux-kit-5' else 'windows'
        key = {'commit': '1' * 40, 'sdk_commit': '2' * 40, 'defines': ['FEATURE'], 'cpu_level': cpu,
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

    def assert_shader_and_sqlite_notices(self, read):
        for name in ('LICENSES/bakinglab_mit.txt', 'LICENSES/gt7_mit.txt', 'LICENSES/minimal_agx_mit.txt',
                     'LICENSES/sqlite_public_domain.txt'):
            self.assertEqual(read(name), (self.source / name).read_bytes())
        self.assertEqual(read('LICENSES/bend-sss/LICENSE.txt'),
                         (self.source / 'thirdparty/bend-sss/LICENSE.txt').read_bytes())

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
            self.assert_shader_and_sqlite_notices(zip.read)
        first_bytes = asset.read_bytes()
        os.utime(self.archive, (1700000000, 1700000000))
        self.assertEqual(write_package(self.source, self.build, output, 'runner', '42').read_bytes(), first_bytes)
        (self.source / 'LICENSE').unlink()
        with self.assertRaisesRegex(ValueError, 'licence file'):
            write_package(self.source, self.build, output, 'runner', '42')

    def test_windows_v4_package_keeps_cpu_level_in_name_and_manifest(self):
        key = self.package_key('llvm-mingw-20261202', 'x86-64-v4')
        asset = write_package(self.source, self.build, self.root / 'packages', 'runner', '42')
        self.assertEqual(asset.name, 'larecomp-code-111111111111-windows-x86_64-x86-64-v4.zip')
        with zipfile.ZipFile(asset) as zip:
            self.assert_manifest(zip.read('manifest.json'), key)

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
            self.assert_shader_and_sqlite_notices(lambda name: bundle.extractfile(name).read())
            self.assert_manifest(bundle.extractfile('manifest.json').read(), key)
        first_bytes = asset.read_bytes()
        os.utime(self.archive, (1700000000, 1700000000))
        repeated = write_package(self.source, self.build, asset.parent, 'runner', '42')
        self.assertEqual(repeated.read_bytes(), first_bytes)

if __name__ == '__main__':
    unittest.main()

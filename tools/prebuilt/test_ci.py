import hashlib
import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import host_tests
from build import PINS, SDK_RELEASES, TOOLCHAIN, fetch, main, sdk_pin
from release import expired_drafts, upload


class HostTests(unittest.TestCase):
    def test_wiring_inputs(self):
        self.assertEqual(host_tests.arguments("rpc_toggle", Path(".")), [[host_tests.ROOT / "src"]])

    def test_skip_diagnostics(self):
        for line in (b"SKIPPED TestWorker", b"curl_get_test: skipped: no libcurl",
                     b"choice box: 0 checks, 0 failed", b"note: the wiring checks were skipped",
                     b"(no src/gpu folder given: the source checks were left out)",
                     b"(no HH_WITH_ORIGINALS: the recompiled functions were not compared)",
                     b"scene_want_test: source check skipped (missing folder)",
                     b"note: built without -DRL_WITH_ORIGINALS: only the reference checks ran",
                     b"info: this Windows decided against the process call: live checks skipped",
                     b"NOTE: the source files were not found under src: the file checks are left out",
                     b"note: src not found; the wave operation scan is skipped",
                     b"(the shader x is not there: the numbers of the shader are not compared)",
                     b"path twins: no image (--image <image.bin>): not run",
                     b"path twins: skipped (twin unavailable in this build)",
                     b"0 skipped, 0 checks", b"SKIP: no adapter"):
            self.assertTrue(host_tests.reports_skip(line), line)
        for line in (b"10 checks, 0 failed", b"0 were skipped", b"0 skipped",
                     b"info: frames repeated or skipped: 0"):
            self.assertFalse(host_tests.reports_skip(line), line)

    @patch("host_tests.subprocess.run")
    def test_ray_probe(self, run):
        for platform, backend in (("windows", "d3d12"), ("linux", "vulkan"), ("macos", "vulkan")):
            with tempfile.TemporaryDirectory() as folder, patch.object(host_tests, "PLATFORM", platform):
                work = Path(folder)
                run.return_value = subprocess.CompletedProcess([], 0)
                self.assertEqual(host_tests.ray_probe("test", work, {}), backend)
                self.assertEqual(host_tests.ray_arguments(backend, work, {}), [backend, work / "rt-as.bin"])
                self.assertEqual(run.call_args_list[-2].args[0], ["test", backend, "--probe"])
                self.assertEqual("-spirv" in run.call_args.args[0], backend == "vulkan")
        with tempfile.TemporaryDirectory() as folder:
            run.return_value = subprocess.CompletedProcess([], 77)
            self.assertIsNone(host_tests.ray_probe("test", Path(folder), {}))
        with tempfile.TemporaryDirectory() as folder, self.assertRaises(subprocess.CalledProcessError):
            run.return_value = subprocess.CompletedProcess(["test"], 1)
            host_tests.ray_probe("test", Path(folder), {})

    @patch("host_tests.summary")
    @patch("host_tests.subprocess.run")
    def test_ray_failures_preserve_other_results(self, run, summary):
        ok = subprocess.CompletedProcess([], 0, b"live checks skipped\n0 were skipped\n")
        probe = subprocess.CompletedProcess([], 0)
        bad = subprocess.CompletedProcess(["probe"], 1, b"device creation failed")
        for stage, results in (("probe", [bad, ok]), ("shader compile", [
                probe, subprocess.CalledProcessError(1, ["dxc"]), ok, ok])):
            with tempfile.TemporaryDirectory() as folder:
                summary.reset_mock()
                run.side_effect = results
                tests = {name: Path(name) for name in ("rt_as_parity", "rtao_trace_device", "other")}
                with self.assertRaises(SystemExit) as exit_code:
                    host_tests.run_tests(tests, Path(folder), {})
                self.assertEqual(exit_code.exception.code, 1)
                messages = "\n".join(call.args[0] for call in summary.call_args_list)
                self.assertIn(f"Failed scenarios — rt_as_parity ({stage})", messages)
                self.assertIn("other: live checks skipped", messages)
                self.assertNotIn("0 were skipped", messages)
                if stage == "probe":
                    self.assertIn("device creation failed", messages)
                else:
                    self.assertIn("rtao_trace_device: live checks skipped", messages)


class Metadata(unittest.TestCase):
    def test_current_sdk_toolchains_and_compiler_archives(self):
        self.assertEqual(TOOLCHAIN, {'windows': 'llvm-mingw-20261202', 'linux': 'linux-kit-6'})
        windows, linux = PINS['windows']['llvm'], PINS['linux']['llvm']
        self.assertTrue(windows[0].endswith('/20261202/llvm-mingw-20261202-ucrt-x86_64.zip'))
        self.assertEqual(windows[1:], ('89853ceeae5863c9e69b13576d0da910b586aff5b250a3a4c2951cd71b497158', 190692164))
        self.assertTrue(linux[0].endswith('/linux-kit-6/llvm-23.1.7-k6-linux-x86_64.tar.br'))
        self.assertEqual(linux[1:], ('2004371701b11596a0be2bba2de072a0383baf4e542c3c70aa7dc3297ecd9260', 112796794))
        self.assertIn('/linux-kit-5/sysroot-jammy-k5-', PINS['linux']['sysroot'][0])

    def test_current_windows_sdk_identity(self):
        commit = 'a' * 40
        url = (f'{SDK_RELEASES}/sdk-{commit[:12]}/'
               f'lar-rxsdk-prebuilt-{commit[:12]}-windows-x86_64-llvm-mingw-20261202.zip')
        entry = {'sdkCommit': commit, 'toolchain': 'llvm-mingw-20261202', 'url': url, 'sha256': '1' * 64, 'size': 20}
        self.assertEqual(sdk_pin({'sdkPrebuilt': entry}, commit, 'windows'), (url, '1' * 64, 20))
        entry['toolchain'] = 'llvm-mingw-20250709'
        with self.assertRaisesRegex(ValueError, 'does not match'):
            sdk_pin({'sdkPrebuilt': entry}, commit, 'windows')

    def test_download_pin_and_cache(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch).resolve()
            path = root / 'asset.zip'
            path.write_bytes(b'valid bytes')
            verified = hashlib.sha256(path.read_bytes()).hexdigest()
            cache = root / 'cache'
            with self.assertRaisesRegex(ValueError, 'size or SHA-256'):
                fetch(cache, path.as_uri(), '0' * 64, path.stat().st_size)
            expected = fetch(cache, path.as_uri(), verified, path.stat().st_size)
            path.unlink()
            self.assertEqual(fetch(cache, path.as_uri(), verified), expected)

    def test_sdk_fragment_checks_toolchain(self):
        commit = 'a' * 40
        url = (f'{SDK_RELEASES}/sdk-{commit[:12]}/'
               f'lar-rxsdk-prebuilt-{commit[:12]}-linux-x86_64-linux-kit-6.tar.br')
        linux = {'sdkCommit': commit, 'toolchain': 'linux-kit-6', 'url': url, 'sha256': '1' * 64, 'size': 20}
        self.assertEqual(sdk_pin({'sdkPrebuiltLinux': linux}, commit, 'linux'), (url, '1' * 64, 20))
        linux['toolchain'] = 'llvm-mingw-20250709'
        with self.assertRaisesRegex(ValueError, 'does not match'):
            sdk_pin({'sdkPrebuiltLinux': linux}, commit, 'linux')

    def test_prune_only_old_code_drafts(self):
        releases = [{'tag_name': f'code-{i:012x}', 'name': f'Prebuilt code {i:012x}', 'id': i,
                     'body': f'Built from LARecomp game commit {i:012x}{"a" * 28}.',
                     'draft': True, 'prerelease': True, 'created_at': f'2026-12-0{6-i}'}
                    for i in range(1, 6)]
        releases[0]['draft'] = False
        releases.append({'tag_name': 'sdk-123', 'id': 0, 'draft': True, 'prerelease': True})
        self.assertEqual([row['id'] for row in expired_drafts(releases)], [2])

    def test_upload_refuses_published_release(self):
        commit = 'a' * 40
        sdk = 'b' * 40
        release = {'id': 7, 'tag_name': f'code-{commit[:12]}', 'name': f'Prebuilt code {commit[:12]}',
                   'body': f'Built from LARecomp game commit {commit}.', 'target_commitish': sdk,
                   'draft': False, 'prerelease': True, 'assets': []}
        with patch('release.gh', return_value=release) as gh:
            with self.assertRaisesRegex(ValueError, 'draft'):
                upload('mzzvxm/LAR-RXSDK', commit, sdk, 7, Path('code.zip'))
            gh.assert_called_once_with('api', 'repos/mzzvxm/LAR-RXSDK/releases/7')

    def test_build_outputs_release_repository_url(self):
        for cpu in ('baseline', 'x86-64-v3', 'x86-64-v4'):
            expected = ('https://github.com/mzzvxm/LAR-RXSDK/releases/download/code-aaaaaaaaaaaa/'
                        f'larecomp-code-aaaaaaaaaaaa-windows-x86_64-{cpu}.zip')
            with tempfile.TemporaryDirectory() as folder:
                root = Path(folder)
                asset = root / expected.rsplit('/', 1)[1]
                asset.write_bytes(b'package')
                key = root / f'build/{cpu}/prebuilt-key.json'
                key.parent.mkdir(parents=True)
                key.write_text(json.dumps({'commit': 'a' * 40, 'os': 'windows', 'cpu_level': cpu}),
                               encoding='utf-8')
                output = root / 'output'
                argv = ['build.py', '--platform', 'windows', '--cpu', cpu, '--work', folder]
                for repo in (None, 'example/mirror', ' '):
                    env = {'GITHUB_REPOSITORY': 'mzzvxm/LARecomp', 'GITHUB_OUTPUT': str(output),
                           'ImageOS': 'windows', 'ImageVersion': 'fixture'}
                    if repo is not None:
                        env['PREBUILT_RELEASE_REPO'] = repo
                    output.write_text('', encoding='utf-8')
                    with (self.subTest(cpu=cpu, repo=repo), patch.dict('os.environ', env, clear=True),
                          patch('sys.argv', argv), patch('build.check_tracked_headers'),
                          patch('build.provision'), patch('build.archive_build') as verify,
                          patch('build.write_package', return_value=asset)):
                        main()
                    verify.assert_called_once()
                    values = dict(line.split('=', 1) for line in output.read_text(encoding='utf-8').splitlines())
                    self.assertEqual(values['asset'], str(asset))
                    if repo == ' ':
                        self.assertNotIn('entry', values)
                    else:
                        url = expected if repo is None else expected.replace('mzzvxm/LAR-RXSDK', repo)
                        self.assertEqual(json.loads(values['entry'])['url'], url)


class Workflow(unittest.TestCase):
    def setUp(self):
        root = Path(__file__).resolve().parents[2] / '.github/workflows'
        caller = (root / 'prebuilt.yml').read_text(encoding='utf-8')
        self.header, _, jobs = caller.partition('\njobs:\n')
        sections = re.split(r'^  ([\w-]+):\n', jobs, flags=re.MULTILINE)
        self.jobs = dict(zip(sections[1::2], sections[2::2], strict=True))
        self.builder = (root / 'prebuilt-build.yml').read_text(encoding='utf-8')

    def test_release_token_is_available_only_to_jobs_with_fresh_checkouts(self):
        token = r'\b(?:GH_TOKEN|PREBUILT_RELEASE_TOKEN(?:_TEMP)?|secrets)\b'
        self.assertNotRegex(self.header, token)
        self.assertNotRegex(self.builder, token)
        commands = {'draft': 'prepare', 'upload': 'upload', 'index': 'finalize'}
        self.assertEqual({name for name, job in self.jobs.items() if re.search(token, job)}, set(commands))
        for name, command in commands.items():
            with self.subTest(job=name):
                job = self.jobs[name]
                self.assertIn("if: github.ref == 'refs/heads/main'", job)
                self.assertIn('runs-on: ubuntu-24.04', job)
                self.assertIn('uses: actions/checkout@', job)
                self.assertNotIn('tools/prebuilt/build.py', job)
                self.assertEqual(len(re.findall(r'^ +run:', job, flags=re.MULTILINE)), 1)
                self.assertIn(f'python3 -B tools/prebuilt/release.py {command}', job)
        for workflow in (self.header, self.builder, *self.jobs.values()):
            self.assertNotIn('github.token', workflow)
            self.assertNotIn('contents: write', workflow)

    def test_all_release_builds_transfer_packages_before_the_index(self):
        builds = ('release-linux-baseline', 'release-linux-v3', 'release-linux-v4',
                  'release-windows-baseline', 'release-windows-v3', 'release-windows-v4')
        upload_job = self.jobs['upload']
        self.assertNotIn('transfer-package:', self.jobs['test-build'])
        for name in builds:
            self.assertIn('uses: ./.github/workflows/prebuilt-build.yml', self.jobs[name])
            self.assertIn("transfer-package: ${{ needs.draft.outputs.release-id != '' }}", self.jobs[name])
            self.assertIn(f'needs.{name}.outputs.artifact-id', upload_job)
        self.assertIn('if: inputs.transfer-package', self.builder)
        self.assertIn('uses: actions/upload-artifact@', self.builder)
        self.assertIn('path: ${{ steps.archive.outputs.asset }}', self.builder)
        self.assertIn('archive: false', self.builder)
        self.assertIn('if-no-files-found: error', self.builder)
        self.assertIn('retention-days: 1', self.builder)
        self.assertIn('uses: actions/download-artifact@', upload_job)
        self.assertIn('path: ${{ runner.temp }}/prebuilt-packages', upload_job)
        self.assertIn('skip-decompress: true', upload_job)
        self.assertIn('digest-mismatch: error', upload_job)
        self.assertIn('python3 -B tools/prebuilt/release.py upload --release-id "$RELEASE_ID" --asset "$asset"', upload_job)
        self.assertRegex(self.jobs['index'], r'(?m)^    needs: \[[^\n]*\bupload\b')

    def test_six_packages_are_built_tested_uploaded_and_indexed(self):
        levels = (('linux', 'baseline'), ('linux', 'x86-64-v3'), ('linux', 'x86-64-v4'),
                  ('windows', 'baseline'), ('windows', 'x86-64-v3'), ('windows', 'x86-64-v4'))
        names = [f'release-{platform}-{cpu.replace("x86-64-", "")}' for platform, cpu in levels]
        self.assertEqual({name for name in self.jobs if name.startswith('release-')}, set(names))
        self.assertIn('        platform: [linux, windows]\n        cpu: [baseline, x86-64-v3, x86-64-v4]\n',
                      self.jobs['test-build'])
        upload = self.jobs['upload']
        index = self.jobs['index']
        self.assertIn('!= 6', upload)
        self.assertIn('Expected six prebuilt packages.', upload)
        for (platform, cpu), name in zip(levels, names, strict=True):
            job = self.jobs[name]
            self.assertIn(f'      platform: {platform}\n      cpu: {cpu}\n', job)
            self.assertIn(f'needs.{name}.outputs.artifact-id', upload)
            entry = f'ENTRY_{platform.upper()}_{cpu.upper().replace("-", "_")}'
            self.assertIn(f'          {entry}: ${{{{ needs.{name}.outputs.entry }}}}', index)
            self.assertRegex(index, rf'(?m)^    needs: \[[^\n]*\b{re.escape(name)}\b')


if __name__ == '__main__':
    unittest.main()

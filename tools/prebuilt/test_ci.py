import hashlib
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from build import SDK_RELEASES, fetch, main, sdk_pin
from release import expired_drafts, upload


class Metadata(unittest.TestCase):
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
               f'lar-rxsdk-prebuilt-{commit[:12]}-linux-x86_64-linux-kit-5.tar.br')
        linux = dict(sdkCommit=commit, toolchain='linux-kit-5', url=url, sha256='1' * 64, size=20)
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
        expected = ('https://github.com/mzzvxm/LAR-RXSDK/releases/download/code-aaaaaaaaaaaa/'
                    'larecomp-code-aaaaaaaaaaaa-windows-x86_64-baseline.zip')
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            asset = root / expected.rsplit('/', 1)[1]
            asset.write_bytes(b'package')
            key = root / 'build/baseline/prebuilt-key.json'
            key.parent.mkdir(parents=True)
            key.write_text(json.dumps({'commit': 'a' * 40, 'os': 'windows', 'cpu_level': 'baseline'}), encoding='utf-8')
            output = root / 'output'
            argv = ['build.py', '--platform', 'windows', '--cpu', 'baseline', '--work', folder]
            for repo in (None, 'example/mirror', ' '):
                env = {'GITHUB_REPOSITORY': 'mzzvxm/LARecomp', 'GITHUB_OUTPUT': str(output),
                       'ImageOS': 'windows', 'ImageVersion': 'fixture'}
                if repo is not None:
                    env['PREBUILT_RELEASE_REPO'] = repo
                output.write_text('', encoding='utf-8')
                with (self.subTest(repo=repo), patch.dict('os.environ', env, clear=True),
                      patch('sys.argv', argv), patch('build.provision'), patch('build.archive_build') as verify,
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


if __name__ == '__main__':
    unittest.main()

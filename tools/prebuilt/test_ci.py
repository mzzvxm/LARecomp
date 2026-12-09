import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from build import SDK_RELEASES, fetch, sdk_pin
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
        releases = [{'tag_name': f'code-{i:012x}', 'name': f'code-{i:012x}',
                     'id': i, 'draft': True, 'created_at': f'2026-12-0{6-i}'}
                    for i in range(1, 6)]
        releases[0]['draft'] = False
        releases.append(dict(tag_name='sdk-123', id=0, draft=True, created_at='2026-01-01'))
        self.assertEqual([row['id'] for row in expired_drafts(releases)], [2])

    def test_upload_refuses_published_release(self):
        commit = 'a' * 40
        release = dict(tag_name=f'code-{commit[:12]}', target_commitish=commit, draft=False)
        with patch('release.gh', return_value=release), patch('release.subprocess.run') as send:
            with self.assertRaisesRegex(ValueError, 'draft'):
                upload('game/repo', commit, 7, Path('code.zip'))
            send.assert_not_called()


if __name__ == '__main__':
    unittest.main()

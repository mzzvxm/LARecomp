import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from package import asset_entry, asset_name, sha256_file
from release import CPU_LEVELS, TOOLCHAINS, finalize, make_index, prepare, upload

REPO = 'example/game'
COMMIT = '1' * 40
API = f'repos/{REPO}/releases'
TAG = f'code-{COMMIT[:12]}'


def row(number, *, draft=True, tag=None, name=None, commit=COMMIT, assets=()):
    tag = tag or f'code-{number:012x}'
    return {'id': number, 'draft': draft, 'tag_name': tag, 'name': tag if name is None else name,
            'target_commitish': commit, 'assets': list(assets),
            'created_at': f'2026-01-{number:02d}T00:00:00Z'}


def missing():
    return subprocess.CalledProcessError(1, ['gh'], stderr='gh: Not Found (HTTP 404)')


class ReleaseTests(unittest.TestCase):
    def test_prune_spares_published_and_other_drafts_and_refetches_before_delete(self):
        releases = [row(1, draft=False), row(2, tag='other-draft'), row(3, tag='code-notes'),
                    row(4, name='Contributor build'), row(5), row(6), row(7), row(8), row(9)]
        with patch('release.gh', side_effect=[
            [releases], row(10, tag=TAG), row(7), None, row(6, name='Renamed'), row(5, draft=False),
        ]) as gh:
            self.assertEqual(prepare(REPO, COMMIT), 10)
        self.assertEqual(json.loads(gh.call_args_list[1].kwargs['body'])['make_latest'], 'false')
        self.assertEqual([call.args for call in gh.call_args_list[2:]], [
            ('api', f'{API}/7'), ('api', '--method', 'DELETE', f'{API}/7'),
            ('api', f'{API}/6'), ('api', f'{API}/5'),
        ])

    def test_existing_conflicting_tag_refuses_without_mutating_releases(self):
        for tagged in (row(7, tag=TAG, draft=False), row(7, tag=TAG, commit='2' * 40),
                       row(7, tag=TAG, name='Renamed')):
            with (self.subTest(tagged=tagged), patch('release.gh', return_value=[[tagged]]) as gh,
                  self.assertRaisesRegex(ValueError, 'exists')):
                prepare(REPO, COMMIT)
            gh.assert_called_once_with('api', '--paginate', '--slurp', f'{API}?per_page=100')

    def test_concurrent_prune_404_on_get_and_delete_is_benign(self):
        releases = [row(i) for i in range(1, 5)]
        with patch('release.gh', side_effect=[[releases], row(5, tag=TAG), missing(), row(1), missing()]) as gh:
            self.assertEqual(prepare(REPO, COMMIT), 5)
        self.assertEqual([call.args for call in gh.call_args_list[2:]], [
            ('api', f'{API}/2'), ('api', f'{API}/1'), ('api', '--method', 'DELETE', f'{API}/1'),
        ])

    def test_prune_error_preserves_new_draft(self):
        error = subprocess.CalledProcessError(1, ['gh'], stderr='gh: Service unavailable (HTTP 503)')
        releases = [row(i) for i in range(1, 4)]
        with patch('release.gh', side_effect=[[releases], row(4, tag=TAG), error]), patch('release.sys.stderr'):
            self.assertEqual(prepare(REPO, COMMIT), 4)

    def test_upload_returns_only_if_the_existing_digest_matches(self):
        with tempfile.TemporaryDirectory() as folder:
            asset = Path(folder) / 'asset.zip'
            asset.write_bytes(b'package')
            digest = f'sha256:{sha256_file(asset)}'
            existing = {'name': asset.name, 'state': 'uploaded', 'digest': digest}
            with patch('release.gh', return_value=row(7, tag=TAG, assets=[existing])) as gh:
                upload(REPO, COMMIT, 7, asset)
                gh.assert_called_once_with('api', f'{API}/7')
            for entry in ({'name': asset.name, 'state': 'uploaded'}, {**existing, 'digest': 'sha256:different'}):
                with self.subTest(entry=entry), patch('release.gh', return_value=row(7, tag=TAG, assets=[entry])) as gh:
                    with self.assertRaisesRegex(ValueError, 'different bytes'):
                        upload(REPO, COMMIT, 7, asset)
                    gh.assert_called_once_with('api', f'{API}/7')

    def test_new_asset_upload_addresses_the_verified_draft_by_id(self):
        asset = Path('package.zip')
        with patch('release.gh', side_effect=[row(7, tag=TAG), {}]) as gh:
            upload(REPO, COMMIT, 7, asset)
        gh.assert_called_with('api', '--method', 'POST',
                              f'https://uploads.github.com/{API}/7/assets?name=package.zip',
                              '--header', 'Content-Type: application/octet-stream', '--input', str(asset))

    def test_upload_retries_partial_asset_only_in_the_owned_draft(self):
        asset = Path('package.zip')
        partial = {'name': asset.name, 'id': 13, 'state': 'starter'}
        endpoint = f'{API}/7'
        for deleted in (None, missing()):
            with patch('release.gh', side_effect=[row(7, tag=TAG, assets=[partial]), deleted, {}]) as gh:
                upload(REPO, COMMIT, 7, asset)
            self.assertEqual(gh.call_args_list[1].args, ('api', '--method', 'DELETE', f'{API}/assets/13'))
            self.assertEqual(gh.call_args_list[2].args[:3], ('api', '--method', 'POST'))
        draft = row(7, tag=TAG, name='Renamed', assets=[partial])
        with patch('release.gh', return_value=draft) as gh, self.assertRaisesRegex(ValueError, 'draft'):
            upload(REPO, COMMIT, 7, asset)
        gh.assert_called_once_with('api', endpoint)

    def packages(self, folder):
        entries = []
        for platform, toolchain in TOOLCHAINS.items():
            for cpu in CPU_LEVELS:
                key = {'os': platform, 'toolchain': toolchain, 'cpu_level': cpu, 'format': 1,
                       'commit': COMMIT, 'sdk_commit': '2' * 40, 'defines': ['FEATURE']}
                asset = folder / asset_name(key)
                asset.write_bytes(asset.name.encode())
                entries.append(asset_entry(REPO, asset, key))
        assets = [{'name': entry['asset'], 'size': entry['size'], 'digest': f'sha256:{entry["sha256"]}',
                   'state': 'uploaded'} for entry in entries]
        return entries, assets

    def test_index_requires_four_verified_assets_and_canonical_keys(self):
        with tempfile.TemporaryDirectory() as folder:
            entries, assets = self.packages(Path(folder))
        self.assertEqual(make_index(REPO, COMMIT, entries, assets),
                         {'schema': 1, 'commit': COMMIT, 'packages': entries})
        with self.assertRaisesRegex(ValueError, 'one entry for each'):
            make_index(REPO, COMMIT, entries[:3], assets)
        windows = [entry for entry in entries if entry['os'] == 'windows']
        self.assertEqual(make_index(REPO, COMMIT, windows, assets, platforms=('windows',))['packages'], windows)
        with self.assertRaisesRegex(ValueError, 'Invalid package key'):
            make_index(REPO, COMMIT, [{**entries[0], 'key_sha256': 'wrong'}, *entries[1:]], assets)
        with self.assertRaisesRegex(ValueError, 'does not match the uploaded asset'):
            make_index(REPO, COMMIT, entries, [{**assets[0], 'digest': None}, *assets[1:]])

    def test_finalize_uploads_index_last_and_publishes_only_when_enabled(self):
        with tempfile.TemporaryDirectory() as folder:
            entries, assets = self.packages(Path(folder))
        draft = row(7, tag=TAG, assets=assets)
        endpoint = f'{API}/7'
        for publish in (False, True):
            operations = []

            def fake_gh(*args, operations=operations):
                operations.append(args[1:3])
                if args == ('api', endpoint):
                    return draft
                if args[2] == 'POST':
                    asset = Path(args[-1])
                    self.assertEqual(asset.name, f'code-prebuilt-{COMMIT[:12]}.json')
                    self.assertEqual(json.loads(asset.read_text(encoding='utf-8'))['packages'], entries)
                else:
                    self.assertEqual(args[2:], ('PATCH', endpoint, '--field', 'draft=false',
                                                '--raw-field', 'make_latest=false'))
                return None

            with self.subTest(publish=publish), patch('release.gh', side_effect=fake_gh):
                finalize(REPO, COMMIT, 7, entries, publish)
                wanted = [(endpoint,), (endpoint,), ('--method', 'POST')]
                self.assertEqual(operations, wanted + ([(endpoint,), ('--method', 'PATCH')] if publish else []))

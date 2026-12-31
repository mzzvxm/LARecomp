import json
import subprocess
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
from unittest.mock import patch

from package import asset_entry, asset_name, identity, sha256_file
from release import CPU_LEVELS, TOOLCHAINS, finalize, main, make_index, prepare, upload

REPO = 'mzzvxm/LAR-RXSDK'
COMMIT = '1' * 40
SDK = '2' * 40
API = f'repos/{REPO}/releases'
TAG = f'code-{COMMIT[:12]}'


def row(number, *, draft=True, prerelease=True, tag=None, name=None, commit=None, target=SDK, body=None, assets=()):
    tag = tag or f'code-{number:012x}'
    commit = commit or tag[5:].ljust(40, '1')
    return {'id': number, 'draft': draft, 'prerelease': prerelease, 'tag_name': tag,
            'name': f'Prebuilt code {tag[5:]}' if name is None else name, 'target_commitish': target,
            'body': f'Built from LARecomp game commit {commit}.' if body is None else body,
            'assets': list(assets)}


def missing():
    return subprocess.CalledProcessError(1, ['gh'], stderr='gh: Not Found (HTTP 404)')


class ReleaseTests(unittest.TestCase):
    def test_prune_spares_published_and_other_drafts_and_refetches_before_delete(self):
        releases = [
            row(1, draft=False), row(2, tag='sdk-111111111111'), row(3, tag='linux-kit-5'),
            row(4, tag='code-notes'), row(5, name='Contributor build'), row(6, body=''),
            row(7, prerelease=False), row(8, commit='3' * 40), *(row(i) for i in range(9, 14)),
        ]
        with patch('release.gh', side_effect=[
            [releases], row(14, tag=TAG), row(11), None, row(10, body=''), row(9, draft=False),
        ]) as gh:
            self.assertEqual(prepare(REPO, COMMIT, SDK), 14)
        created = json.loads(gh.call_args_list[1].kwargs['body'])
        self.assertEqual((created['tag_name'], created['name'], created['target_commitish']),
                         (TAG, 'Prebuilt code 111111111111', SDK))
        self.assertIn(f'\n\nBuilt from LARecomp game commit {COMMIT}.', created['body'])
        self.assertEqual((created['draft'], created['prerelease'], created['make_latest']), (True, True, 'false'))
        self.assertEqual([call.args for call in gh.call_args_list[2:]], [
            ('api', f'{API}/11'), ('api', '--method', 'DELETE', f'{API}/11'),
            ('api', f'{API}/10'), ('api', f'{API}/9'),
        ])

    def test_existing_conflicting_tag_refuses_without_mutating_releases(self):
        for tagged in (row(7, tag=TAG, draft=False), row(7, tag=TAG, commit=COMMIT[:12] + '2' * 28),
                       row(7, tag=TAG, name='Renamed'), row(7, tag=TAG, target=COMMIT)):
            with (self.subTest(tagged=tagged), patch('release.gh', return_value=[[tagged]]) as gh,
                  self.assertRaisesRegex(ValueError, 'exists')):
                prepare(REPO, COMMIT, SDK)
            gh.assert_called_once_with('api', '--paginate', '--slurp', f'{API}?per_page=100')

    def test_packages_that_are_public_already_need_no_draft_and_no_build(self):
        packages = [f'larecomp-code-{COMMIT[:12]}-{platform}-{cpu}.zip' for platform in TOOLCHAINS for cpu in CPU_LEVELS]
        names = [*packages, f'code-prebuilt-{COMMIT[:12]}.json']

        def published(names, state='uploaded'):
            return row(7, tag=TAG, draft=False, assets=[{'name': name, 'state': state} for name in names])

        with patch('release.gh', return_value=[[published(names)]]) as gh:
            self.assertIsNone(prepare(REPO, COMMIT, SDK))
        gh.assert_called_once_with('api', '--paginate', '--slurp', f'{API}?per_page=100')
        for incomplete in (published(names[1:]), published(packages), published(names, 'starter')):
            with (self.subTest(assets=incomplete['assets']), patch('release.gh', return_value=[[incomplete]]),
                  self.assertRaisesRegex(ValueError, 'exists')):
                prepare(REPO, COMMIT, SDK)

    def test_prepare_tells_the_workflow_whether_to_build(self):
        with tempfile.TemporaryDirectory() as folder:
            for number, (release_id, written) in enumerate([(7, 'release-id=7\npublished=false\n'),
                                                            (None, 'release-id=\npublished=true\n')]):
                output = Path(folder) / str(number)
                environment = {'GH_TOKEN': 'token', 'PREBUILT_RELEASE_REPO': REPO, 'GITHUB_REPOSITORY': 'mzzvxm/LARecomp',
                               'GITHUB_SHA': COMMIT, 'GITHUB_OUTPUT': str(output)}
                with (self.subTest(release_id=release_id), patch.dict('release.os.environ', environment),
                      patch('release.sys.argv', ['release.py', 'prepare']), patch('release.prepare', return_value=release_id),
                      redirect_stdout(StringIO())):
                    main()
                self.assertEqual(output.read_text(encoding='utf-8'), written)

    def test_concurrent_prune_404_on_get_and_delete_is_benign(self):
        releases = [row(i) for i in range(1, 5)]
        with patch('release.gh', side_effect=[[releases], row(5, tag=TAG), missing(), row(1), missing()]) as gh:
            self.assertEqual(prepare(REPO, COMMIT, SDK), 5)
        self.assertEqual([call.args for call in gh.call_args_list[2:]], [
            ('api', f'{API}/2'), ('api', f'{API}/1'), ('api', '--method', 'DELETE', f'{API}/1'),
        ])

    def test_prune_error_preserves_new_draft(self):
        error = subprocess.CalledProcessError(1, ['gh'], stderr='gh: Service unavailable (HTTP 503)')
        releases = [row(i) for i in range(1, 4)]
        with patch('release.gh', side_effect=[[releases], row(4, tag=TAG), error]), patch('release.sys.stderr'):
            self.assertEqual(prepare(REPO, COMMIT, SDK), 4)

    def test_prepare_with_skip_prune_preserves_other_drafts(self):
        releases = [row(i) for i in range(1, 4)]
        with patch('release.gh', side_effect=[[releases], row(4, tag=TAG)]) as gh:
            self.assertEqual(prepare(REPO, COMMIT, SDK, skip_prune=True), 4)
        self.assertEqual(gh.call_count, 2)

    def test_missing_token_or_repository_disables_publication(self):
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder) / 'output'
            for setting, reason in [('GH_TOKEN', 'release token'), ('PREBUILT_RELEASE_REPO', 'release repository')]:
                env = {'GITHUB_REPOSITORY': 'mzzvxm/LARecomp', 'GH_TOKEN': 'fixture', 'GITHUB_OUTPUT': str(output),
                       'PREBUILT_RELEASE_REPO': REPO}
                env[setting] = ''
                output.write_text('', encoding='utf-8')
                with (self.subTest(setting=setting), patch.dict('os.environ', env, clear=True),
                      patch('sys.argv', ['release.py', 'prepare']), patch('release.gh') as gh,
                      redirect_stdout(StringIO()) as message):
                    main()
                gh.assert_not_called()
                self.assertEqual(message.getvalue(), f'Skipping prebuilt publication because the {reason} is missing.\n')
                self.assertEqual(output.read_text(encoding='utf-8'), 'release-id=\npublished=false\n')

    def test_cli_refuses_the_game_repository_without_calling_github(self):
        env = {'GITHUB_REPOSITORY': 'mzzvxm/LARecomp', 'GH_TOKEN': 'fixture',
               'PREBUILT_RELEASE_REPO': ' MZZVXM/larecomp '}
        with (patch.dict('os.environ', env, clear=True), patch('sys.argv', ['release.py', 'prepare']),
              patch('release.gh') as gh, redirect_stderr(StringIO()) as message,
              self.assertRaises(SystemExit) as exit_code):
            main()
        gh.assert_not_called()
        self.assertEqual(exit_code.exception.code, 2)
        self.assertIn('must differ from the game repository', message.getvalue())

    def test_cli_reads_the_sdk_pin_for_the_default_repository(self):
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder) / 'output'
            env = {'GITHUB_REPOSITORY': 'mzzvxm/LARecomp', 'GITHUB_SHA': COMMIT, 'GH_TOKEN': 'fixture',
                   'GITHUB_OUTPUT': str(output)}
            pin = Path(__file__).resolve().parents[2] / 'tools/release/lar-rxsdk.pin'
            with (patch.dict('os.environ', env, clear=True), patch('sys.argv', ['release.py', 'prepare']),
                  patch('release.prepare', return_value=7) as prepare_draft):
                main()
            prepare_draft.assert_called_once_with(REPO, COMMIT, pin.read_text(encoding='utf-8').strip(), skip_prune=False)
            self.assertEqual(output.read_text(encoding='utf-8'), 'release-id=7\npublished=false\n')

    def test_upload_returns_only_if_the_existing_digest_matches(self):
        with tempfile.TemporaryDirectory() as folder:
            asset = Path(folder) / 'asset.zip'
            asset.write_bytes(b'package')
            digest = f'sha256:{sha256_file(asset)}'
            existing = {'name': asset.name, 'state': 'uploaded', 'digest': digest}
            with patch('release.gh', return_value=row(7, tag=TAG, assets=[existing])) as gh:
                upload(REPO, COMMIT, SDK, 7, asset)
                gh.assert_called_once_with('api', f'{API}/7')
            for entry in ({'name': asset.name, 'state': 'uploaded'}, {**existing, 'digest': 'sha256:different'}):
                with self.subTest(entry=entry), patch('release.gh', return_value=row(7, tag=TAG, assets=[entry])) as gh:
                    with self.assertRaisesRegex(ValueError, 'different bytes'):
                        upload(REPO, COMMIT, SDK, 7, asset)
                    gh.assert_called_once_with('api', f'{API}/7')

    def test_new_asset_upload_addresses_the_verified_draft_by_id(self):
        asset = Path('package.zip')
        with patch('release.gh', side_effect=[row(7, tag=TAG), {}]) as gh:
            upload(REPO, COMMIT, SDK, 7, asset)
        gh.assert_called_with('api', '--method', 'POST',
                              f'https://uploads.github.com/{API}/7/assets?name=package.zip',
                              '--header', 'Content-Type: application/octet-stream', '--input', str(asset))

    def test_upload_retries_partial_asset_only_in_the_owned_draft(self):
        asset = Path('package.zip')
        partial = {'name': asset.name, 'id': 13, 'state': 'starter'}
        endpoint = f'{API}/7'
        for deleted in (None, missing()):
            with patch('release.gh', side_effect=[row(7, tag=TAG, assets=[partial]), deleted, {}]) as gh:
                upload(REPO, COMMIT, SDK, 7, asset)
            self.assertEqual(gh.call_args_list[1].args, ('api', '--method', 'DELETE', f'{API}/assets/13'))
            self.assertEqual(gh.call_args_list[2].args[:3], ('api', '--method', 'POST'))
        for draft in (row(7, tag=TAG, name='Renamed', assets=[partial]),
                      row(7, tag=TAG, target=COMMIT, assets=[partial])):
            with patch('release.gh', return_value=draft) as gh, self.assertRaisesRegex(ValueError, 'draft'):
                upload(REPO, COMMIT, SDK, 7, asset)
            gh.assert_called_once_with('api', endpoint)

    def packages(self, folder):
        entries = []
        for platform, toolchain in TOOLCHAINS.items():
            for cpu in CPU_LEVELS:
                key = {'os': platform, 'toolchain': toolchain, 'cpu_level': cpu, 'format': 1,
                       'commit': COMMIT, 'sdk_commit': SDK, 'defines': ['FEATURE']}
                asset = folder / asset_name(key)
                asset.write_bytes(asset.name.encode())
                entries.append(asset_entry(REPO, asset, key))
        assets = [{'name': entry['asset'], 'size': entry['size'], 'digest': f'sha256:{entry["sha256"]}',
                   'state': 'uploaded'} for entry in entries]
        return entries, assets

    def test_index_requires_six_verified_assets_and_canonical_keys(self):
        self.assertEqual(CPU_LEVELS, ('baseline', 'x86-64-v3', 'x86-64-v4'))
        with tempfile.TemporaryDirectory() as folder:
            entries, assets = self.packages(Path(folder))
        self.assertEqual(len(entries), 6)
        self.assertEqual({(entry['os'], entry['cpu_level']) for entry in entries},
                         {('linux', 'baseline'), ('linux', 'x86-64-v3'), ('linux', 'x86-64-v4'),
                          ('windows', 'baseline'), ('windows', 'x86-64-v3'), ('windows', 'x86-64-v4')})
        self.assertIn('larecomp-code-111111111111-windows-x86_64-x86-64-v4.zip',
                      {entry['asset'] for entry in entries})
        self.assertIn('larecomp-code-111111111111-linux-x86_64-x86-64-v4.tar.br',
                      {entry['asset'] for entry in entries})
        self.assertEqual(make_index(REPO, COMMIT, entries, assets),
                         {'schema': 1, 'commit': COMMIT, 'packages': entries})
        with self.assertRaisesRegex(ValueError, 'one entry for each'):
            make_index(REPO, COMMIT, entries[:3], assets)
        without_v4 = [entry for entry in entries if entry['cpu_level'] != 'x86-64-v4']
        with self.assertRaisesRegex(ValueError, 'one entry for each'):
            make_index(REPO, COMMIT, without_v4, assets)
        windows = [entry for entry in entries if entry['os'] == 'windows']
        self.assertEqual(make_index(REPO, COMMIT, windows, assets, platforms=('windows',))['packages'], windows)
        with self.assertRaisesRegex(ValueError, 'Invalid package key'):
            make_index(REPO, COMMIT, [{**entries[0], 'key_sha256': 'wrong'}, *entries[1:]], assets)
        with self.assertRaisesRegex(ValueError, 'does not match the uploaded asset'):
            make_index(REPO, COMMIT, entries, [{**assets[0], 'digest': None}, *assets[1:]])

    def test_finalize_cli_reads_all_six_package_entries(self):
        with tempfile.TemporaryDirectory() as folder:
            entries, _ = self.packages(Path(folder))
        pin = Path(__file__).resolve().parents[2] / 'tools/release/lar-rxsdk.pin'
        names = [f'ENTRY_{platform.upper()}_{cpu.upper().replace("-", "_")}'
                 for platform in TOOLCHAINS for cpu in CPU_LEVELS]
        self.assertEqual(names, ['ENTRY_LINUX_BASELINE', 'ENTRY_LINUX_X86_64_V3', 'ENTRY_LINUX_X86_64_V4',
                                 'ENTRY_WINDOWS_BASELINE', 'ENTRY_WINDOWS_X86_64_V3', 'ENTRY_WINDOWS_X86_64_V4'])
        env = {'GITHUB_REPOSITORY': 'mzzvxm/LARecomp', 'GITHUB_SHA': COMMIT, 'GH_TOKEN': 'fixture',
               'PREBUILT_RELEASE_REPO': REPO, 'PUBLISH_PREBUILT_CODE': 'false',
               **{name: json.dumps(entry, separators=(',', ':')) for name, entry in zip(names, entries, strict=True)}}
        with (patch.dict('os.environ', env, clear=True),
              patch('sys.argv', ['release.py', 'finalize', '--release-id', '7']),
              patch('release.finalize') as finalize):
            main()
        finalize.assert_called_once_with(REPO, COMMIT, pin.read_text(encoding='utf-8').strip(), 7, entries, False)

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
                                                '--field', 'prerelease=true', '--raw-field', 'make_latest=false'))
                return None

            with self.subTest(publish=publish), patch('release.gh', side_effect=fake_gh):
                finalize(REPO, COMMIT, SDK, 7, entries, publish)
                wanted = [(endpoint,), (endpoint,), ('--method', 'POST')]
                self.assertEqual(operations, wanted + ([(endpoint,), ('--method', 'PATCH')] if publish else []))

    def test_finalize_refuses_packages_for_another_sdk_commit(self):
        with tempfile.TemporaryDirectory() as folder:
            entries, assets = self.packages(Path(folder))
        key = {**entries[0]['key'], 'sdk_commit': COMMIT}
        entries[0] = {**entries[0], 'key': key, 'key_sha256': identity(key)}
        with (patch('release.gh', return_value=row(7, tag=TAG, assets=assets)) as gh,
              self.assertRaisesRegex(ValueError, 'SDK commits')):
            finalize(REPO, COMMIT, SDK, 7, entries, publish=True)
        gh.assert_called_once_with('api', f'{API}/7')

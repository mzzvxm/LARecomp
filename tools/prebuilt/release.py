"""Prepare, fill and optionally publish releases of prebuilt archives."""

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path
from urllib.parse import quote

from package import asset_name, asset_url, identity, release_repository, sha256_file

TOOLCHAINS = {'linux': 'linux-kit-6', 'windows': 'llvm-mingw-20261202'}
CPU_LEVELS = ('baseline', 'x86-64-v3', 'x86-64-v4')
SDK_PIN = Path(__file__).resolve().parents[2] / 'tools/release/lar-rxsdk.pin'
COMMIT_MARKER = 'Built from LARecomp game commit '


def game_commit(release):
    tag = release['tag_name']
    if (release.get('prerelease') is not True or not re.fullmatch(r'code-[0-9a-f]{12}', tag)
            or release.get('name') != f'Prebuilt code {tag[5:]}'):
        return None
    commits = re.findall(rf'^{COMMIT_MARKER}([0-9a-f]{{40}})\.\r?$', release.get('body') or '', re.MULTILINE)
    return commits[0] if len(commits) == 1 and commits[0].startswith(tag[5:]) else None


def draft_game_commit(release):
    return game_commit(release) if release.get('draft') is True else None


def is_published(release, commit, sdk_commit):
    """True when this commit's packages and their index are public already, as when main moves to a release branch's tip."""
    uploaded = [asset['name'] for asset in release.get('assets') or [] if asset['state'] == 'uploaded']
    packages = [name for name in uploaded if name.startswith(f'larecomp-code-{commit[:12]}-')]
    return (release.get('draft') is False and game_commit(release) == commit and release['target_commitish'] == sdk_commit
            and len(packages) == len(TOOLCHAINS) * len(CPU_LEVELS) and f'code-prebuilt-{commit[:12]}.json' in uploaded)


def expired_drafts(releases):
    ordered = sorted(filter(draft_game_commit, releases), key=lambda row: row['id'], reverse=True)
    return ordered[3:]


def gh(*args, body=None):
    result = subprocess.run(['gh', *args], input=body, check=True, capture_output=True, text=True, timeout=360)
    return json.loads(result.stdout) if result.stdout.strip() else None


def prune(api, releases, keep_id):
    for release in expired_drafts(releases):
        if release['id'] == keep_id:
            continue
        endpoint = f'{api}/{release["id"]}'
        try:
            current = gh('api', endpoint)
            if (current['id'] == release['id']
                    and draft_game_commit(current) == draft_game_commit(release)):
                gh('api', '--method', 'DELETE', endpoint)
        except subprocess.CalledProcessError as error:
            if 'HTTP 404' not in (error.stderr or ''):
                print(f'Could not prune draft {release["id"]}: {error.stderr}', file=sys.stderr)
        except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
            print(f'Could not prune draft {release["id"]}: {error}', file=sys.stderr)


def prepare(repo, commit, sdk_commit, *, skip_prune=False):
    """The id of this commit's draft, or None when its packages are public already."""
    tag = f'code-{commit[:12]}'
    api = f'repos/{repo}/releases'
    pages = gh('api', '--paginate', '--slurp', f'{api}?per_page=100')
    releases = [release for page in pages for release in page]
    draft = next((release for release in releases if release['tag_name'] == tag), None)
    if draft is None:
        try:
            draft = gh('api', '--method', 'POST', api, '--input', '-', body=json.dumps({
                'tag_name': tag, 'name': f'Prebuilt code {commit[:12]}', 'target_commitish': sdk_commit,
                'draft': True, 'prerelease': True, 'make_latest': 'false',
                'body': ("The LARecomp launcher downloads these packages of the project's own code.\n\n"
                         f'{COMMIT_MARKER}{commit}.'),
            }))
        except subprocess.CalledProcessError as error:
            raise ValueError(f'Could not create draft {tag}: {error.stderr}') from error
        releases.append(draft)
    if is_published(draft, commit, sdk_commit):
        return None
    if draft_game_commit(draft) != commit or draft['target_commitish'] != sdk_commit:
        raise ValueError(f'{tag} exists and is not this commit’s draft')
    if not skip_prune:
        prune(api, releases, draft['id'])
    return draft['id']


def live_draft(repo, commit, sdk_commit, release_id):
    release = gh('api', f'repos/{repo}/releases/{release_id}')
    if (release.get('id') != release_id or draft_game_commit(release) != commit
            or release['target_commitish'] != sdk_commit):
        raise ValueError(f'Release {release_id} is not this commit’s draft')
    return release


def upload(repo, commit, sdk_commit, release_id, asset):
    release = live_draft(repo, commit, sdk_commit, release_id)
    existing = next((entry for entry in release['assets'] if entry['name'] == asset.name), None)
    if existing:
        if existing['state'] == 'uploaded':
            if existing.get('digest') != f'sha256:{sha256_file(asset)}':
                raise ValueError(f'{asset.name} already exists with different bytes in the draft')
            return
        try:
            gh('api', '--method', 'DELETE', f'repos/{repo}/releases/assets/{existing["id"]}')
        except subprocess.CalledProcessError as error:
            if 'HTTP 404' not in (error.stderr or ''):
                raise
    endpoint = f'https://uploads.github.com/repos/{repo}/releases/{release_id}/assets?name={quote(asset.name, safe="")}'
    gh('api', '--method', 'POST', endpoint, '--header', 'Content-Type: application/octet-stream', '--input', str(asset))


def make_index(repo, commit, entries, assets, *, platforms=TOOLCHAINS):
    targets = {(platform, cpu) for platform in platforms for cpu in CPU_LEVELS}
    if len(entries) != len(targets) or {(entry['os'], entry['cpu_level']) for entry in entries} != targets:
        raise ValueError('The release index requires one entry for each OS and CPU level.')
    uploaded = {asset['name']: asset for asset in assets if asset['state'] == 'uploaded'}
    for entry in entries:
        key = entry['key']
        platform, cpu = entry['os'], entry['cpu_level']
        if (key['format'] != 1 or key['commit'] != commit or key['os'] != platform or key['cpu_level'] != cpu
                or key['toolchain'] != TOOLCHAINS[platform] or key['defines'] != sorted(set(key['defines']))
                or len(key['sdk_commit']) != 40 or entry['key_sha256'] != identity(key)):
            raise ValueError(f'Invalid package key for {platform} {cpu}.')
        name = asset_name(key)
        actual = uploaded.get(name, {})
        if (entry['asset'] != name or entry['url'] != asset_url(repo, commit, name)
                or entry['size'] <= 0 or entry['size'] != actual.get('size')
                or f'sha256:{entry["sha256"]}' != actual.get('digest')):
            raise ValueError(f'Package metadata does not match the uploaded asset {name}.')
    return {'schema': 1, 'commit': commit, 'packages': sorted(entries, key=lambda row: (row['os'], row['cpu_level']))}


def finalize(repo, commit, sdk_commit, release_id, entries, publish):
    draft = live_draft(repo, commit, sdk_commit, release_id)
    index = make_index(repo, commit, entries, draft['assets'])
    if any(entry['key']['sdk_commit'] != sdk_commit for entry in entries):
        raise ValueError('Package SDK commits do not match the release target.')
    with tempfile.TemporaryDirectory() as folder:
        asset = Path(folder) / f'code-prebuilt-{commit[:12]}.json'
        asset.write_text(json.dumps(index, ensure_ascii=False, sort_keys=True) + '\n', encoding='utf-8', newline='\n')
        upload(repo, commit, sdk_commit, release_id, asset)
    if publish:
        live_draft(repo, commit, sdk_commit, release_id)
        gh('api', '--method', 'PATCH', f'repos/{repo}/releases/{release_id}',
           '--field', 'draft=false', '--field', 'prerelease=true', '--raw-field', 'make_latest=false')


def write_release_id(release_id):
    with Path(os.environ['GITHUB_OUTPUT']).open('a', encoding='utf-8') as output:
        output.write(f'release-id={release_id or ""}\n')
        output.write(f'published={"true" if release_id is None else "false"}\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('prepare', 'upload', 'finalize'))
    parser.add_argument('--release-id', type=int)
    parser.add_argument('--asset', type=Path)
    parser.add_argument('--skip-prune', action='store_true', help='Prepare a draft without pruning other drafts')
    args = parser.parse_args()
    repo = release_repository()
    if repo:
        if not re.fullmatch(r'[A-Za-z0-9-]+/(?!\.{1,2}$)[A-Za-z0-9_.-]+', repo):
            parser.error('The prebuilt release repository must be an owner/repository name.')
        if repo.casefold().removesuffix('.git') == os.environ['GITHUB_REPOSITORY'].casefold():
            parser.error('The prebuilt release repository must differ from the game repository.')
    token = os.environ.get('GH_TOKEN', '').strip()
    if not repo or not token:
        missing = 'release repository' if not repo else 'release token'
        print(f'Skipping prebuilt publication because the {missing} is missing.')
        if args.command == 'prepare':
            write_release_id('')
        return
    commit = os.environ['GITHUB_SHA']
    sdk_commit = SDK_PIN.read_text(encoding='utf-8').strip()
    if not all(re.fullmatch(r'[0-9a-f]{40}', value) for value in (commit, sdk_commit)):
        parser.error('The game and SDK commits must be full lowercase Git commit IDs.')
    if args.command == 'prepare':
        release_id = prepare(repo, commit, sdk_commit, skip_prune=args.skip_prune)
        if release_id is None:
            print(f'The packages of {commit[:12]} are public already. Nothing to build.')
        write_release_id(release_id)
    elif args.command == 'upload':
        if args.release_id is None or args.asset is None:
            parser.error('upload requires --release-id and --asset')
        upload(repo, commit, sdk_commit, args.release_id, args.asset)
    else:
        if args.release_id is None:
            parser.error('finalize requires --release-id')
        entries = [json.loads(os.environ[f'ENTRY_{platform.upper()}_{cpu.upper().replace("-", "_")}'])
                   for platform in TOOLCHAINS for cpu in CPU_LEVELS]
        finalize(repo, commit, sdk_commit, args.release_id, entries, os.environ.get('PUBLISH_PREBUILT_CODE') == 'true')


if __name__ == '__main__':
    main()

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

from package import asset_name, asset_url, identity, sha256_file

TOOLCHAINS = {'linux': 'linux-kit-5', 'windows': 'llvm-mingw-20250709'}
CPU_LEVELS = ('baseline', 'x86-64-v3')


def code_draft(release):
    tag = release['tag_name']
    return release['draft'] and release.get('name') == tag and re.fullmatch(r'code-[0-9a-f]{12}', tag) is not None


def expired_drafts(releases):
    ordered = sorted(filter(code_draft, releases), key=lambda row: row['id'], reverse=True)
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
            if current['id'] == release['id'] and code_draft(current):
                gh('api', '--method', 'DELETE', endpoint)
        except subprocess.CalledProcessError as error:
            if 'HTTP 404' not in (error.stderr or ''):
                print(f'Could not prune draft {release["id"]}: {error.stderr}', file=sys.stderr)
        except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
            print(f'Could not prune draft {release["id"]}: {error}', file=sys.stderr)


def prepare(repo, commit):
    tag = f'code-{commit[:12]}'
    api = f'repos/{repo}/releases'
    pages = gh('api', '--paginate', '--slurp', f'{api}?per_page=100')
    releases = [release for page in pages for release in page]
    draft = next((release for release in releases if release['tag_name'] == tag), None)
    if draft is None:
        try:
            draft = gh('api', '--method', 'POST', api, '--input', '-', body=json.dumps({
                'tag_name': tag, 'name': tag, 'target_commitish': commit, 'draft': True,
                'make_latest': 'false',
            }))
        except subprocess.CalledProcessError as error:
            raise ValueError(f'Could not create draft {tag}: {error.stderr}') from error
        releases.append(draft)
    if not code_draft(draft) or draft['target_commitish'] != commit or draft['tag_name'] != tag:
        raise ValueError(f'{tag} exists and is not this commit’s draft')
    prune(api, releases, draft['id'])
    return draft['id']


def live_draft(repo, commit, release_id):
    release = gh('api', f'repos/{repo}/releases/{release_id}')
    if (release.get('id') != release_id or not code_draft(release) or release['target_commitish'] != commit
            or release['tag_name'] != f'code-{commit[:12]}'):
        raise ValueError(f'Release {release_id} is not this commit’s draft')
    return release


def upload(repo, commit, release_id, asset):
    release = live_draft(repo, commit, release_id)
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


def finalize(repo, commit, release_id, entries, publish):
    draft = live_draft(repo, commit, release_id)
    index = make_index(repo, commit, entries, draft['assets'])
    with tempfile.TemporaryDirectory() as folder:
        asset = Path(folder) / f'code-prebuilt-{commit[:12]}.json'
        asset.write_text(json.dumps(index, ensure_ascii=False, sort_keys=True) + '\n', encoding='utf-8', newline='\n')
        upload(repo, commit, release_id, asset)
    if publish:
        live_draft(repo, commit, release_id)
        gh('api', '--method', 'PATCH', f'repos/{repo}/releases/{release_id}',
           '--field', 'draft=false', '--raw-field', 'make_latest=false')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('prepare', 'upload', 'finalize'))
    parser.add_argument('--release-id', type=int)
    parser.add_argument('--asset', type=Path)
    args = parser.parse_args()
    repo, commit = os.environ['GITHUB_REPOSITORY'], os.environ['GITHUB_SHA']
    if args.command == 'prepare':
        release_id = prepare(repo, commit)
        with Path(os.environ['GITHUB_OUTPUT']).open('a', encoding='utf-8') as output:
            output.write(f'release-id={release_id}\n')
    elif args.command == 'upload':
        if args.release_id is None or args.asset is None:
            parser.error('upload requires --release-id and --asset')
        upload(repo, commit, args.release_id, args.asset)
    else:
        if args.release_id is None:
            parser.error('finalize requires --release-id')
        entries = [json.loads(os.environ[f'ENTRY_{platform.upper()}_{cpu.upper().replace("-", "_")}'])
                   for platform in TOOLCHAINS for cpu in CPU_LEVELS]
        finalize(repo, commit, args.release_id, entries, os.environ.get('PUBLISH_PREBUILT_CODE') == 'true')


if __name__ == '__main__':
    main()

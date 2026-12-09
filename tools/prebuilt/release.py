"""Prepare and prune draft releases for prebuilt archives."""

import argparse
import json
import os
from pathlib import Path
import subprocess

from package import sha256_file


def code_draft(release):
    return release['draft'] and release['tag_name'].startswith('code-')


def expired_drafts(releases):
    ordered = sorted(filter(code_draft, releases), key=lambda row: (row['created_at'], row['id']), reverse=True)
    return ordered[3:]


def gh(*args, body=None):
    result = subprocess.run(['gh', *args], input=body, check=True, capture_output=True, text=True, timeout=360)
    return json.loads(result.stdout) if result.stdout.strip() else None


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
            }))
        except subprocess.CalledProcessError as error:
            raise ValueError(f'Could not create draft {tag}: {error.stderr}') from error
        releases.append(draft)
    if not code_draft(draft) or draft['target_commitish'] != commit:
        raise ValueError(f'{tag} exists and is not this commit’s draft')
    expired = expired_drafts(releases)
    for release in expired:
        endpoint = f'{api}/{release["id"]}'
        if code_draft(gh('api', endpoint)):
            gh('api', '--method', 'DELETE', endpoint)
    if draft in expired:
        raise ValueError(f'{tag} is older than the three retained code drafts')
    return draft['id']


def upload(repo, commit, release_id, asset):
    release = gh('api', f'repos/{repo}/releases/{release_id}')
    if not code_draft(release) or release['target_commitish'] != commit or release['tag_name'] != f'code-{commit[:12]}':
        raise ValueError(f'Release {release_id} is not this commit’s draft')
    existing = next((entry for entry in release['assets'] if entry['name'] == asset.name), None)
    if existing:
        if existing.get('digest') != f'sha256:{sha256_file(asset)}':
            raise ValueError(f'{asset.name} already exists with different bytes in the draft')
        return
    subprocess.run(['gh', 'release', 'upload', release['tag_name'], str(asset), '--repo', repo],
                   check=True, timeout=300)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('prepare', 'upload'))
    parser.add_argument('--release-id', type=int)
    parser.add_argument('--asset', type=Path)
    args = parser.parse_args()
    repo, commit = os.environ['GITHUB_REPOSITORY'], os.environ['GITHUB_SHA']
    if args.command == 'prepare':
        release_id = prepare(repo, commit)
        with Path(os.environ['GITHUB_OUTPUT']).open('a', encoding='utf-8') as output:
            output.write(f'release-id={release_id}\n')
    else:
        if args.release_id is None or args.asset is None:
            parser.error('upload requires --release-id and --asset')
        upload(repo, commit, args.release_id, args.asset)


if __name__ == '__main__':
    main()

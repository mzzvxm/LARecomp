"""Build the distribution container from a verified public archive."""

import argparse
import hashlib
import json
import subprocess
import tarfile
import tempfile
import zipfile
from pathlib import Path

LICENSES = (
    'LICENSE', 'LICENSE-ADDITIONAL-TERMS.md', 'NOTICE',
    'thirdparty/o1heap/LICENSE', 'thirdparty/tomlplusplus/LICENSE',
    'thirdparty/plume/LICENSE', 'thirdparty/plume/contrib/D3D12MemoryAllocator/LICENSE.txt',
    'thirdparty/plume/contrib/D3D12MemoryAllocator/NOTICES.txt',
    'thirdparty/plume/contrib/VulkanMemoryAllocator/LICENSE.txt',
    'thirdparty/plume/contrib/Vulkan-Headers/LICENSE.md', 'thirdparty/plume/contrib/volk/LICENSE.md',
    'thirdparty/LAR-XenosRecomp/LICENSE.md', 'thirdparty/LAR-XenosRecomp/thirdparty/fmt/LICENSE',
    'thirdparty/LAR-XenosRecomp/thirdparty/xxHash/LICENSE',
    'thirdparty/LAR-XenosRecomp/thirdparty/zstd/LICENSE',
    'thirdparty/ffx-fsr1/LICENSE.txt', 'thirdparty/ffx-fsr1/SOURCE.txt',
    'thirdparty/fxaa/LICENSE', 'thirdparty/smaa/LICENSE.txt', 'thirdparty/monocypher/LICENCE.md',
)


def sha256_file(path):
    with path.open('rb') as stream:
        digest = hashlib.sha256()
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def identity(key):
    canonical = json.dumps(key, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode('utf-8')
    return hashlib.sha256(canonical).hexdigest()


def asset_name(key):
    platform = key['os']
    suffix = {'windows': 'zip', 'linux': 'tar.br'}[platform]
    return f'larecomp-code-{key["commit"][:12]}-{platform}-x86_64-{key["cpu_level"]}.{suffix}'


def asset_entry(repo, asset, key):
    return {'os': key['os'], 'cpu_level': key['cpu_level'], 'asset': asset.name,
            'url': asset_url(repo, key['commit'], asset.name),
            'size': asset.stat().st_size, 'sha256': sha256_file(asset),
            'key': key, 'key_sha256': identity(key)}


def asset_url(repo, commit, name):
    return f'https://github.com/{repo}/releases/download/code-{commit[:12]}/{name}'


def write_package(source, build, output, image, image_version, *, brotli='brotli'):
    key = json.loads((build / 'prebuilt-key.json').read_text(encoding='utf-8'))
    archive = build / 'larecomp-public.a'
    platform = key['os']
    basename = asset_name(key)
    output.mkdir(parents=True, exist_ok=True)
    manifest = {**key, 'sha256': sha256_file(archive), 'size': archive.stat().st_size,
                'runner': {'image': image, 'version': image_version}}
    with tempfile.TemporaryDirectory(dir=output) as folder:
        scratch = Path(folder)
        record = scratch / 'manifest.json'
        record.write_text(json.dumps(manifest, indent=2, sort_keys=True) + '\n', encoding='utf-8')
        files = [(archive, archive.name), (record, record.name)]
        for name in LICENSES:
            if platform == 'linux' and '/D3D12MemoryAllocator/' in name:
                continue
            path = source / name
            if not path.is_file() or not path.resolve().is_relative_to(source.resolve()):
                raise ValueError(f'Package licence file is missing or outside the source: {name}')
            label = f'LICENSES/{name.removeprefix("thirdparty/")}'
            files.append((path, label))
        package = scratch / basename
        if platform == 'windows':
            with zipfile.ZipFile(package, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as bundle:
                for path, name in files:
                    bundle.write(path, name)
        else:
            tar = scratch / 'package.tar'
            with tarfile.open(tar, 'w') as bundle:
                for path, name in files:
                    bundle.add(path.resolve(), arcname=name, recursive=False)
            subprocess.run([brotli, '-q', '5', '-o', str(package), str(tar)], check=True, timeout=300)
        final = output / basename
        package.replace(final)
    return final


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--image', required=True)
    parser.add_argument('--image-version', required=True)
    args = parser.parse_args()
    print(write_package(args.source, args.build, args.output, args.image, args.image_version))


if __name__ == '__main__':
    main()

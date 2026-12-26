"""Build, verify and package one CPU level using the player toolchain."""

import argparse
import json
import os
import shutil
import subprocess
import tarfile
import tempfile
import zipfile
from pathlib import Path
from urllib.request import urlopen

from checks import check_archive, check_line_endings, check_tracked_headers, vendor_hashes
from package import (
    SDK_REPOSITORY,
    asset_entry,
    release_repository,
    sha256_file,
    write_package,
)

SDK_RELEASES = f'https://github.com/{SDK_REPOSITORY}/releases/download'
CMAKE_RELEASES = 'https://github.com/Kitware/CMake/releases/download/v4.4.4'
NINJA_RELEASES = 'https://github.com/ninja-build/ninja/releases/download/v1.13.2'
PINS = {
    'windows': {
        'llvm': (('https://github.com/mstorsjo/llvm-mingw/releases/download/20261202/'
                  'llvm-mingw-20261202-ucrt-x86_64.zip'),
                 '89853ceeae5863c9e69b13576d0da910b586aff5b250a3a4c2951cd71b497158', 190692164),
        'cmake': (f'{CMAKE_RELEASES}/cmake-4.4.4-windows-x86_64.zip',
                  'bace36e94b31c68ab6fa295f26dfa11219e0701cf7c94b0284a7d1cb13dac536', 54400562),
        'ninja': (f'{NINJA_RELEASES}/ninja-win.zip',
                  '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65', 291570),
    },
    'linux': {
        'llvm': (f'{SDK_RELEASES}/linux-kit-6/llvm-23.1.7-k6-linux-x86_64.tar.br',
                 '2004371701b11596a0be2bba2de072a0383baf4e542c3c70aa7dc3297ecd9260', 112796794),
        'sysroot': (f'{SDK_RELEASES}/linux-kit-5/sysroot-jammy-k5-linux-x86_64.tar.br',
                    'd174b23dce1887cdc9f85d91523851791910ad016277dd9e440335afeb418a39', 44213084),
        'cmake': (f'{CMAKE_RELEASES}/cmake-4.4.4-linux-x86_64.tar.gz',
                  'e5bb807f7728cb60cd8b27ebc97a2edb469b68655f21e844a600c3575b76f5bb', 64865570),
        'ninja': (f'{NINJA_RELEASES}/ninja-linux.zip',
                  '5749cbc4e668273514150a80e387a957f933c6ed3f5f11e03fb30955e2bbead6', 134040),
    },
}
TOOLCHAIN = {'windows': 'llvm-mingw-20261202', 'linux': 'linux-kit-6'}


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8'))


def fetch(root, url, sha256, size=None):
    root.mkdir(parents=True, exist_ok=True)
    file = root / url.rsplit('/', 1)[-1]

    def verified(path):
        return ((size is None or path.stat().st_size == size) and sha256_file(path) == sha256)

    if file.is_file() and verified(file):
        return file
    print(f'Downloading {url}', flush=True)
    with tempfile.TemporaryDirectory(dir=root) as folder:
        part = Path(folder) / file.name
        with urlopen(url, timeout=120) as response, part.open('wb') as stream:
            shutil.copyfileobj(response, stream)
        if not verified(part):
            raise ValueError(f'Download has the wrong size or SHA-256: {url}')
        part.replace(file)
    return file


def unpack(file, destination):
    if destination.is_dir():
        return destination
    with tempfile.TemporaryDirectory(dir=destination.parent) as folder:
        scratch = Path(folder)
        unpacked = scratch / 'unpacked'
        unpacked.mkdir()
        if file.name.endswith('.zip'):
            with zipfile.ZipFile(file) as archive:
                archive.extractall(unpacked)
        else:
            if file.name.endswith('.tar.br'):
                tar = scratch / 'archive.tar'
                subprocess.run(['brotli', '-d', '-o', tar, file], check=True, timeout=180)
                file = tar
            with tarfile.open(file) as archive:
                archive.extractall(unpacked, filter='data')
        entries = list(unpacked.iterdir())
        if len(entries) == 1 and entries[0].is_dir() and not entries[0].is_symlink():
            unpacked = entries[0]
        unpacked.rename(destination)
    return destination


def sdk_pin(fragment, commit, platform):
    tag = f'sdk-{commit[:12]}'
    entry = fragment['sdkPrebuilt' if platform == 'windows' else 'sdkPrebuiltLinux']
    toolchain = TOOLCHAIN[platform]
    suffix = 'zip' if platform == 'windows' else 'tar.br'
    asset = f'lar-rxsdk-prebuilt-{commit[:12]}-{platform}-x86_64-{toolchain}.{suffix}'
    if (entry['sdkCommit'] != commit or entry['toolchain'] != toolchain
            or entry['url'] != f'{SDK_RELEASES}/{tag}/{asset}'):
        raise ValueError(f'SDK release does not match {commit} and {toolchain}')
    return entry['url'], entry['sha256'], entry['size']


def provision(source, root, platform):
    root.mkdir(parents=True, exist_ok=True)
    for name, pin in PINS[platform].items():
        unpack(fetch(root / 'downloads', *pin), root / name)
    if platform == 'linux':
        (root / 'ninja/ninja').chmod(0o755)
    commit = read_json(source / 'launcher-recipe.json')['sdk']['commit']
    with urlopen(f'{SDK_RELEASES}/sdk-{commit[:12]}/sdk-prebuilt-{commit[:12]}.json', timeout=120) as response:
        pin = sdk_pin(json.load(response), commit, platform)
    unpack(fetch(root / 'downloads', *pin), root / 'sdk')
    deps = read_json(source / 'cmake/deps.json')
    if platform == 'windows':
        kit = deps['kits']['dxc_host']
        pin = kit['url'], kit['zip_sha256'], kit['zip_size']
    else:
        kit = deps['local_kits']['dxc_linux']
        pin = kit['url'], kit['archive_sha256']
    unpack(fetch(root / 'downloads', *pin), root / 'dxc')


def configure_options(root, platform):
    exe = '.exe' if platform == 'windows' else ''
    llvm = root / 'llvm/bin'
    cmake = root / f'cmake/bin/cmake{exe}'
    ninja = root / f'ninja/ninja{exe}'
    env = os.environ.copy()
    path = [llvm, cmake.parent, ninja.parent, root / 'sdk/bin']
    options = {'CMAKE_PREFIX_PATH': root / 'sdk', 'CMAKE_MAKE_PROGRAM': ninja,
               'CMAKE_C_COMPILER': llvm / f'clang{exe}', 'CMAKE_CXX_COMPILER': llvm / f'clang++{exe}',
               'CMAKE_AR': llvm / f'llvm-ar{exe}', 'CMAKE_RANLIB': llvm / f'llvm-ranlib{exe}',
               'LARECOMP_DXC_HOST_DIR': root / 'dxc'}
    if platform == 'windows':
        options['CMAKE_RC_COMPILER'] = llvm / 'x86_64-w64-mingw32-windres.exe'
    else:
        sysroot = root / 'sysroot'
        common = (f'--sysroot="{sysroot}"\n-fuse-ld=lld\n--rtlib=compiler-rt\n'
                  '--unwindlib=libgcc\n-Wno-unused-command-line-argument\n')
        (llvm / 'clang.cfg').write_text(common, encoding='utf-8')
        (llvm / 'clang++.cfg').write_text(common + '-stdlib=libc++\n', encoding='utf-8')
        path.insert(0, sysroot / 'hostbin')
        options.update(CMAKE_SYSROOT=sysroot, LARECOMP_DXC_LINUX_DIR=root / 'dxc',
                       PKG_CONFIG_EXECUTABLE=sysroot / 'hostbin/pkg-config')
        env['LD_LIBRARY_PATH'] = str(root / 'llvm/lib/x86_64-unknown-linux-gnu')
        env['PKG_CONFIG_SYSROOT_DIR'] = str(sysroot)
        env['PKG_CONFIG_LIBDIR'] = os.pathsep.join(str(sysroot / folder) for folder in (
            'usr/lib/x86_64-linux-gnu/pkgconfig', 'usr/lib/pkgconfig', 'usr/share/pkgconfig'))
        env.pop('PKG_CONFIG_PATH', None)
    env['PATH'] = os.pathsep.join([*map(str, path), env['PATH']])
    llvm_dis = llvm / f'llvm-dis{exe}'
    if not llvm_dis.is_file():
        # Some llvm-mingw kits ship clang and llvm-ar but omit llvm-dis.
        llvm_dis = llvm / f'clang{exe}'
    return (cmake, ninja, llvm / f'llvm-ar{exe}', llvm_dis, env,
            [f'-D{key}={value.as_posix()}' for key, value in options.items()])


def archive_build(source, root, build, platform, cpu, jobs, vendor_roots=()):
    if (source / 'generated').exists() or any(source.rglob('*.xex')):
        raise ValueError('The archive source tree must be free of game files and translated code.')
    cmake, ninja, ar, llvm_dis, env, options = configure_options(root, platform)
    preset = 'win-amd64-release' if platform == 'windows' else 'linux-amd64-release'
    subprocess.run([cmake, '--preset', preset, '-B', build, *options, '-DLARECOMP_PUBLIC_ARCHIVE_ONLY=ON',
                    f'-DLARECOMP_CPU_LEVEL={cpu}', '-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF',
                    '-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF'], cwd=source, env=env, check=True)
    subprocess.run([cmake, '--build', build, '--parallel', str(jobs), '--target', 'larecomp_public_archive'],
                   env=env, check=True)
    if (source / 'generated').exists():
        raise ValueError('The archive build generated game code.')
    roots = [root / name for name in ('llvm', 'sdk', 'sysroot') if (root / name).is_dir()]
    check_archive(argparse.Namespace(source=source, build=build, ninja=ninja, ar=ar,
                                     llvm_dis=llvm_dis,
                                     input_root=roots, path_root=[root], vendor_root=vendor_roots, tracked=True))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--platform', choices=TOOLCHAIN, required=True)
    parser.add_argument('--cpu', choices=('baseline', 'x86-64-v3', 'x86-64-v4'), required=True)
    parser.add_argument('--work', type=Path, required=True)
    parser.add_argument('--jobs', type=int, default=4)
    parser.add_argument('--vendor-root', type=Path, action='append', default=[])
    args = parser.parse_args()
    root = args.work.resolve()
    source = Path(__file__).resolve().parents[2]
    kit = root / 'kit'
    build = root / 'build' / args.cpu
    check_line_endings(source)
    check_tracked_headers(source, vendor_hashes(source, args.vendor_root))
    provision(source, kit, args.platform)
    archive_build(source, kit, build, args.platform, args.cpu, args.jobs, args.vendor_root)
    asset = write_package(source, build, root / 'packages', os.environ['ImageOS'], os.environ['ImageVersion'])
    print(asset, flush=True)
    if out := os.environ.get('GITHUB_OUTPUT'):
        with Path(out).open('a', encoding='utf-8') as stream:
            stream.write(f'asset={asset}\n')
            if repo := release_repository():
                key = read_json(build / 'prebuilt-key.json')
                entry = asset_entry(repo, asset, key)
                stream.write(f'entry={json.dumps(entry, separators=(",", ":"))}\n')


if __name__ == '__main__':
    main()

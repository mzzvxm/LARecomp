"""Verify the provenance of every member of the public archive."""

import argparse
import hashlib
import json
import re
import subprocess
import sys
import tempfile
import threading
from collections import Counter
from fnmatch import fnmatchcase
from pathlib import Path

TARGET = 'larecomp_public_archive'
OBJECT_TARGETS = (
    'CMakeFiles/larecomp.dir/src/*',
    'CMakeFiles/larecomp.dir/thirdparty/monocypher/*',
    'CMakeFiles/larecomp_o1heap.dir/thirdparty/o1heap/*',
    'src/gpu/CMakeFiles/larecomp_gpu.dir/*',
    'src/shaderpack/CMakeFiles/larecomp_shaderpack.dir/*',
    'src/shaderpack/CMakeFiles/larecomp_file_replace.dir/*',
    'src/shaderpack/lar-xenosrecomp/XenosRecomp/CMakeFiles/XenosRecompLib.dir/*',
    'src/shaderpack/lar-xenosrecomp/thirdparty/fmt/CMakeFiles/fmt.dir/*',
    'src/citypack/CMakeFiles/larecomp_citypack.dir/*',
    'src/citypack/CMakeFiles/larecomp_zstd.dir/*',
    'thirdparty/plume/CMakeFiles/plume.dir/*',
)
BUILD_INPUTS = (
    'larecomp-public.a', 'larecomp-public.mri', 'settings_ui_data.h', 'ui_expr_data.h', 'liblarecomp.a',
    'liblarecomp_o1heap.a', 'src/citypack/liblarecomp_citypack.a', 'src/citypack/liblarecomp_zstd.a',
    'src/shaderpack/liblarecomp_shaderpack.a', 'src/shaderpack/liblarecomp_file_replace.a',
    'src/shaderpack/lar-xenosrecomp/XenosRecomp/libXenosRecompLib.a',
    'src/shaderpack/lar-xenosrecomp/thirdparty/fmt/libfmt.a', 'thirdparty/plume/libplume.a',
    'src/shaderpack/lar-xenosrecomp/XenosRecomp/shader_common_text.cpp',
    'src/shaderpack/generated/*_bytes.inc', 'src/gpu/shaders/*.hlsl.dxil.h',
    'src/gpu/shaders/*.hlsl.spirv.h', 'src/gpu/shaders/host_shader_stems.inc',
)
VENDOR_DIRS = {'vendor', 'kits', 'fidelityfx', 'fidelityfx-sdk', 'streamline', 'ngx', 'nrd', 'xess', 'nvapi'}
VENDOR_PREFIXES = ('ffx_', 'xess_', 'sl_', 'nvsdk_ngx', 'nrddescs')
VENDOR_NAMES = {'sl.h', 'nrd.h', 'nrd.hlsli', 'nvapi.h'}
LEGACY_PUBLIC_HEADERS = {'ffx_a.h', 'ffx_fsr1.h'}
HEADER_SUFFIXES = {'', '.h', '.hpp', '.hxx', '.hlsli', '.inc', '.inl'}
CODE_SUFFIXES = HEADER_SUFFIXES | {'.c', '.cc', '.cpp', '.cxx'}
INCLUDE = re.compile(rb'^\s*#\s*include\s*[<"]([^>"]+)', re.MULTILINE)


def forbidden(path, local_sources):
    name = path.name.casefold()
    return (name.removesuffix('.obj').removesuffix('.o') in local_sources
            or path.suffix.lower() in {'.xex', '.rpf', '.iso', '.pack', '.pch', '.gch'}
            or name == 'race_line_twin_gen.h')


def vendor_name(path):
    name = path.name.casefold()
    return (name in VENDOR_NAMES or (path.suffix.casefold() in {'.h', '.hpp', '.hlsli'}
            and name.startswith(VENDOR_PREFIXES) and name not in LEGACY_PUBLIC_HEADERS))


def project_source(path, source, tracked):
    if tracked is None or path not in tracked or not path.is_relative_to(source):
        return False
    relative = path.relative_to(source)
    return (relative.parts[:1] == ('src',)
            and not any(part.casefold() in VENDOR_DIRS for part in relative.parts[1:-1]))


def local_sources_from_cmake(text):
    result = set()
    for block in re.findall(r'set\(LARECOMP_PREBUILT_LOCAL_\w+\s+(.*?)\)', text, re.DOTALL):
        result.update(re.findall(r'\b(?:src|thirdparty)/[^\s()#]+\.(?:cpp|c|cc)',
                                 re.sub(r'#.*', '', block)))
    return result


class NameScan:
    def __init__(self, local_sources):
        self.local_sources = local_sources
        self.candidates = []
        self.local_refs = set()
        self.public_refs = set()

    def add(self, path, content):
        parts = Path(path).parts
        if not parts or parts[0] not in {'src', 'thirdparty'}:
            return
        vendor_dir = any(part.casefold() in VENDOR_DIRS for part in parts[1:-1])
        project = parts[0] == 'src' and not vendor_dir
        name = Path(path).name.casefold()
        if not project and (vendor_name(Path(path)) or (vendor_dir and Path(path).suffix.casefold() in HEADER_SUFFIXES)):
            self.candidates.append((path, name, vendor_name(Path(path))))
        if (content is None or any(part in {'test', 'tests'} or part.endswith('-test') for part in parts[:-1])
                or Path(path).name.endswith('_test.cpp')):
            return
        refs = self.local_refs if path in self.local_sources else self.public_refs
        for value in INCLUDE.findall(content):
            refs.add(value.decode('utf-8', errors='replace').replace('\\', '/').split('/')[-1].casefold())

    def check(self):
        for path, name, named in self.candidates:
            local_only = name in self.local_refs and name not in self.public_refs
            if not local_only and (named or name in self.public_refs):
                raise ValueError(f'archive depends on a local-only input: {path}')


def vendor_hashes(source, vendor_roots=()):
    """Identify pinned kit headers and any additional supplied vendor trees by content."""
    manifest = json.loads((source / 'cmake/deps.json').read_text(encoding='utf-8'))
    hashes = manifest_hashes(manifest)
    add_vendor_roots(hashes, vendor_roots)
    return hashes


def add_vendor_roots(hashes, vendor_roots):
    for root in vendor_roots:
        if not root.is_dir():
            raise ValueError(f'vendor root is not a directory: {root}')
        for path in root.rglob('*'):
            if path.is_file():
                hashes.add(file_hash(path))


def manifest_hashes(manifest):
    hashes = set()
    for section in ('kits', 'local_kits'):
        for kit in manifest[section].values():
            for entry in kit.get('files', ()):
                if Path(entry['path']).suffix.casefold() in HEADER_SUFFIXES - {''}:
                    digest = entry['sha256'].casefold()
                    if len(digest) != 64 or any(char not in '0123456789abcdef' for char in digest):
                        raise ValueError(f'invalid vendor header digest: {entry["path"]}')
                    hashes.add(digest)
    if not hashes:
        raise ValueError('vendor header manifest has no digests')
    return hashes


def check_vendor_header(path, hashes):
    if hashes and path.is_file() and file_hash(path) in hashes:
        raise ValueError(f'archive depends on a vendor header: {path}')


def file_hash(path):
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def check_tracked_headers(source, hashes):
    entries = output('git', '-C', str(source), 'ls-files', '-z', '--recurse-submodules').split('\0')
    cmake = source / 'cmake/PrebuiltArchive.cmake'
    scan = NameScan(local_sources_from_cmake(cmake.read_text(encoding='utf-8')) if cmake.exists() else set())
    for entry in entries:
        if entry:
            path = source / entry
            check_vendor_header(path, hashes)
            content = path.read_bytes() if path.is_file() and path.suffix.casefold() in CODE_SUFFIXES else None
            scan.add(entry, content)
    scan.check()


def check_commit_headers(source, commit, hashes, prefix='', scan=None):
    """Read the requested Git trees, including pinned submodules, without using the working tree."""
    root = scan is None
    if root:
        cmake = subprocess.run(['git', '-C', str(source), 'show', f'{commit}:cmake/PrebuiltArchive.cmake'],
                               capture_output=True, text=True, encoding='utf-8', timeout=180, check=False)
        scan = NameScan(local_sources_from_cmake(cmake.stdout) if cmake.returncode == 0 else set())
    listing = subprocess.check_output(['git', '-C', str(source), 'ls-tree', '-rz', commit], timeout=180)
    blobs = []
    for item in listing.split(b'\0'):
        if not item:
            continue
        info, raw_path = item.split(b'\t', 1)
        _, kind, digest = info.split(b' ', 2)
        path = raw_path.decode('utf-8')
        if kind == b'commit':
            check_commit_headers(source / path, digest.decode('ascii'), hashes, prefix + path + '/', scan)
        elif kind == b'blob':
            blobs.append((digest, prefix + path))
    if not blobs:
        if root:
            scan.check()
        return
    with tempfile.TemporaryFile() as requests:
        requests.write(b''.join(digest + b'\n' for digest, _ in blobs))
        requests.seek(0)
        process = subprocess.Popen(['git', '-C', str(source), 'cat-file', '--batch'],
                                   stdin=requests, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        timer = threading.Timer(180, process.kill)
        timer.start()
        try:
            for digest, path in blobs:
                header = process.stdout.readline().split(b' ')
                if len(header) != 3 or header[0] != digest or header[1] != b'blob':
                    raise ValueError(f'cannot read tracked input from Git: {path}')
                remaining = int(header[2])
                content_hash = hashlib.sha256()
                content = bytearray() if Path(path).suffix.casefold() in CODE_SUFFIXES else None
                while remaining:
                    block = process.stdout.read(min(remaining, 1024 * 1024))
                    if not block:
                        raise ValueError(f'incomplete tracked input from Git: {path}')
                    remaining -= len(block)
                    content_hash.update(block)
                    if content is not None:
                        content.extend(block)
                if process.stdout.read(1) != b'\n':
                    raise ValueError(f'incomplete tracked input from Git: {path}')
                if content_hash.hexdigest() in hashes:
                    raise ValueError(f'archive depends on a vendor header: {path}')
                scan.add(path, bytes(content) if content is not None else None)
            if process.wait() != 0:
                raise ValueError('cannot read tracked inputs from Git')
        finally:
            timer.cancel()
            if process.poll() is None:
                process.kill()
                process.wait()
            process.stdout.close()
    if root:
        scan.check()


def output(*command):
    return subprocess.check_output(command, encoding='utf-8', errors='strict', timeout=180)


def matches(path, patterns):
    return any(fnmatchcase(path, pattern) for pattern in patterns)


def object_paths(inputs, build, local_sources=()):
    objects = set()
    for path in inputs:
        if path.suffix not in {'.obj', '.o'}:
            continue
        if (not path.is_relative_to(build) or forbidden(path, local_sources)
                or not matches(path.relative_to(build).as_posix(), OBJECT_TARGETS)):
            raise ValueError(f'archive object is outside the public target set: {path}')
        objects.add(path)
    if not objects:
        raise ValueError('archive input graph has no compiled objects')
    return objects


def check_members(objects, members):
    expected = Counter(path.name for path in objects)
    actual = Counter(members)
    if actual != expected:
        raise ValueError(f'archive members differ from public objects: extra {dict(actual - expected)}, '
                         f'missing {dict(expected - actual)}')


def compiled_dependencies(log, build, objects):
    current = None
    covered = set()
    for line in log.splitlines():
        if line and not line[0].isspace():
            name, _, status = line.rpartition(': #deps ')
            current = (build / name).resolve() if status.endswith('(VALID)') else None
            if current in objects:
                covered.add(current)
        elif line.strip() and current in objects:
            yield build / line.strip()
    if objects - covered:
        missing = ', '.join(str(path) for path in sorted(objects - covered)[:5])
        raise ValueError(f'archive objects lack current compiler dependency records: {missing}')


def check_closure(inputs, source, build, trusted_roots, tracked=None, local_sources=(),
                  hashes=(), vendor_roots=(), dependencies=(), require_tracked=True):
    roots = [source, build, *trusted_roots]
    for path in sorted(set(inputs)):
        if any(path.is_relative_to(root) for root in vendor_roots):
            raise ValueError(f'archive depends on a vendor input: {path}')
        if path in dependencies or path.suffix.casefold() in HEADER_SUFFIXES:
            check_vendor_header(path, hashes)
        relative = next((path.relative_to(root) for root in roots if path.is_relative_to(root)), path)
        if (forbidden(path, local_sources) or (vendor_name(path) and not project_source(path, source, tracked))
                or any(part.casefold() in VENDOR_DIRS for part in relative.parts)):
            raise ValueError(f'archive depends on a local-only input: {path}')
        if path.is_relative_to(build):
            relative = path.relative_to(build).as_posix()
            allowed = relative == '.' or matches(relative, (*BUILD_INPUTS, *OBJECT_TARGETS))
        elif path.is_relative_to(source):
            relative = path.relative_to(source)
            allowed = ((relative.parts[:1] in {('src',), ('thirdparty',), ('cmake',)}
                        or relative.is_relative_to(Path('documentation/contract/cpp')))
                       and not any(part.casefold() in {'_deps', 'generated_game'}
                                   for part in relative.parts))
        else:
            allowed = any(path.is_relative_to(root) for root in trusted_roots)
        if not allowed:
            raise ValueError(f'archive input is outside the public closure: {path}')
        if (require_tracked and tracked is not None and path.is_relative_to(source) and not path.is_relative_to(build)
                and path not in tracked):
            raise ValueError(f'archive input is not tracked in the recursive source checkout: {path}')


def check_strings(archive, roots):
    needles = {}
    for root in roots:
        normalized = root.resolve().as_posix().rstrip('/')
        for spelling in {normalized, normalized.replace('/', '\\')}:
            for encoding in ('utf-8', 'utf-16le', 'utf-16be'):
                needles[spelling.encode(encoding).lower()] = normalized
    overlap = max(map(len, needles)) - 1
    tail = b''
    with archive.open('rb') as stream:
        while chunk := stream.read(1024 * 1024):
            block = tail + chunk.lower()
            for needle, root in needles.items():
                if needle in block:
                    raise ValueError(f'archive embeds an absolute path under {root}')
            tail = block[-overlap:]


ABSOLUTE_PATH = re.compile(
    r'(?i)(?<![A-Za-z0-9_.+/:])(?:[A-Z]:[\\/]|\\\\|/(?!/|[A-Z][A-Z0-9_-]*:))[^\s"\']*')


def check_bitcode_paths(archive, members, ar, llvm_dis):
    occurrences = {}
    with tempfile.TemporaryDirectory(prefix='larecomp-public-archive-') as temporary:
        work = Path(temporary)
        for index, member in enumerate(members, start=1):
            occurrences[member] = occurrences.get(member, 0) + 1
            member_dir = work / str(index)
            member_dir.mkdir()
            subprocess.run([str(ar), 'xN', str(occurrences[member]), str(archive), member],
                           cwd=member_dir, check=True, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=180)
            path = member_dir / member
            if not path.is_file():
                raise ValueError(f'archive member was not extracted: {member}')
            disassembler = Path(llvm_dis)
            if disassembler.name.casefold().startswith('clang'):
                command = [str(disassembler), '-S', '-emit-llvm', '-x', 'ir', member, '-o', '-']
            else:
                command = [str(disassembler), member, '-o', '-']
            result = subprocess.run(command, cwd=member_dir, check=False,
                                    capture_output=True, timeout=180)
            if result.returncode:
                detail = result.stderr.decode('utf-8', errors='replace').strip()
                raise ValueError(f'archive member is not LLVM bitcode: {member}: {detail}')
            text = result.stdout.decode('utf-8', errors='replace')
            match = ABSOLUTE_PATH.search(text)
            if match:
                raise ValueError(f'archive member {member} contains absolute path: {match.group(0)}')


def check_archive(args):
    source, build = args.source.resolve(), args.build.resolve()
    archive = build / 'larecomp-public.a'
    registry = (build / 'prebuilt-local-sources.txt').read_text(encoding='utf-8')
    local_sources = {Path(source).name.casefold() for source in registry.splitlines()}
    if not local_sources:
        raise ValueError('The local source registry is empty.')
    ninja = [str(args.ninja), '-C', str(build), '-t']
    inputs = {(build / line).resolve() for line in output(*ninja, 'inputs', TARGET).splitlines() if line}
    objects = object_paths(inputs, build, local_sources)
    members = output(str(args.ar), 't', str(archive)).splitlines()
    check_members(objects, members)
    headers = set(compiled_dependencies(output(*ninja, 'deps'), build, objects))
    headers = {path.resolve() for path in headers}
    inputs.update(headers)
    entries = output('git', '-C', str(source), 'ls-files', '-z', '--recurse-submodules').split('\0')
    tracked = {source / entry for entry in entries if entry}
    vendor_roots = [path.resolve() for path in getattr(args, 'vendor_root', [])]
    hashes = vendor_hashes(source, vendor_roots)
    check_closure(inputs, source, build, [path.resolve() for path in args.input_root], tracked, local_sources,
                  hashes, vendor_roots, headers, getattr(args, 'tracked', False))
    check_strings(archive, [source, build, Path.home(), *args.input_root, *args.path_root])
    check_bitcode_paths(archive, members, args.ar, args.llvm_dis)
    print(f'Checked {len(objects)} archive members and {len(inputs)} distinct inputs.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--scan-commit', help='Check tracked headers at this commit before building')
    parser.add_argument('--build', type=Path)
    parser.add_argument('--ninja', type=Path)
    parser.add_argument('--ar', type=Path)
    parser.add_argument('--llvm-dis', type=Path)
    parser.add_argument('--input-root', type=Path, action='append', default=[])
    parser.add_argument('--path-root', type=Path, action='append', default=[])
    parser.add_argument('--vendor-root', type=Path, action='append', default=[])
    parser.add_argument('--tracked', action='store_true', help='Require tracked inputs in a recursive Git checkout')
    try:
        args = parser.parse_args()
        if args.scan_commit:
            manifest = json.loads(output('git', '-C', str(args.source), 'show',
                                         f'{args.scan_commit}:cmake/deps.json'))
            hashes = manifest_hashes(manifest)
            add_vendor_roots(hashes, args.vendor_root)
            check_commit_headers(args.source, args.scan_commit, hashes)
            print('Checked tracked headers at the requested commit.')
        else:
            if not all((args.build, args.ninja, args.ar, args.llvm_dis)):
                parser.error('--build, --ninja, --ar and --llvm-dis are required when checking an archive')
            check_archive(args)
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())

"""Build a small public archive and check its ThinLTO objects for source paths."""

import argparse
import re
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cmake', required=True)
    parser.add_argument('--cc', required=True)
    parser.add_argument('--cxx', required=True)
    parser.add_argument('--ar', required=True)
    parser.add_argument('--llvm-dis', required=True)
    parser.add_argument('--ninja', required=True)
    parser.add_argument('--work', type=Path, required=True)
    args = parser.parse_args()
    root = args.work.resolve()
    source = root / 'source with spaces'
    build = root / 'build with spaces'
    source.mkdir(parents=True, exist_ok=True)
    module = (Path(__file__).resolve().parents[1] / 'PrebuiltArchive.cmake').as_posix()
    source.joinpath('CMakeLists.txt').write_text(f'''cmake_minimum_required(VERSION 3.25)
project(archive_fixture LANGUAGES C CXX)
include("{module}")
foreach(lib IN LISTS LARECOMP_PREBUILT_LIBRARIES ITEMS larecomp_gpu)
  set(one "${{CMAKE_CURRENT_SOURCE_DIR}}/${{lib}}_one.cpp")
  set(two "${{CMAKE_CURRENT_SOURCE_DIR}}/${{lib}}_two.c")
  file(WRITE "${{one}}" "const char *path() {{ return __FILE__; }}\\n")
  file(WRITE "${{two}}" "const char *other(void) {{ return __FILE__; }}\\n")
  add_library(${{lib}} STATIC "${{one}}" "${{two}}")
  target_compile_options(${{lib}} PRIVATE -flto=thin)
endforeach()
set(LARECOMP_PREBUILT_SDK_ROOT "${{CMAKE_BINARY_DIR}}/sdk")
larecomp_public_archive()
''', encoding='utf-8', newline='\n')
    command = [args.cmake, '-G', 'Ninja', '-S', str(source), '-B', str(build),
               '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_C_COMPILER=' + Path(args.cc).as_posix(),
               '-DCMAKE_CXX_COMPILER=' + Path(args.cxx).as_posix(), '-DCMAKE_AR=' + Path(args.ar).as_posix(),
               '-DCMAKE_MAKE_PROGRAM=' + Path(args.ninja).as_posix()]
    subprocess.run(command, check=True)
    subprocess.run([args.cmake, '--build', str(build), '--target', 'larecomp_public_archive'], check=True)
    archive = build / 'larecomp-public.a'
    members = subprocess.run([args.ar, 't', str(archive)], check=True, capture_output=True,
                             text=True).stdout.splitlines()
    extracted = root / 'extracted'
    extracted.mkdir(exist_ok=True)
    subprocess.run([args.ar, 'x', str(archive)], cwd=extracted, check=True)
    if not members:
        raise RuntimeError('public archive contains no members')
    absolute_path = re.compile(
        r'(?i)(?<![A-Za-z0-9_.+/:])(?:[A-Z]:[\\/]|\\\\|/(?!/|[A-Z][A-Z0-9_-]*:))[^\s"\']*')
    checked = 0
    for member in members:
        path = extracted / member
        if not path.is_file():
            raise RuntimeError(f'archive member was not extracted: {member}')
        ir = extracted / (member + '.ll')
        result = subprocess.run([args.llvm_dis, member, '-o', ir.name], cwd=extracted,
                                capture_output=True, text=True)
        if result.returncode:
            raise RuntimeError(f'archive member is not LLVM bitcode: {member}: {result.stderr.strip()}')
        text = ir.read_text(encoding='utf-8', errors='replace')
        match = absolute_path.search(text)
        if match:
            raise RuntimeError(f'archive member {member} contains absolute path: {match.group(0)}')
        checked += 1
    print(f'PASS: disassembled and path-scanned {checked} bitcode archive members')


if __name__ == '__main__':
    main()

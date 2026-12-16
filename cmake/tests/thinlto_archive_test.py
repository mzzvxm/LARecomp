"""Build a small public archive and check its ThinLTO objects for source paths."""

import argparse
import os
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cmake', required=True)
    parser.add_argument('--cc', required=True)
    parser.add_argument('--cxx', required=True)
    parser.add_argument('--ar', required=True)
    parser.add_argument('--ninja', required=True)
    parser.add_argument('--work', type=Path, required=True)
    args = parser.parse_args()
    root = args.work.resolve()
    source = root / 'source with spaces'
    build = root / 'build with spaces'
    source.mkdir(parents=True, exist_ok=True)
    source.joinpath('one.cpp').write_text('const char *path() { return __FILE__; }\n', encoding='utf-8', newline='\n')
    source.joinpath('two.c').write_text('const char *other(void) { return __FILE__; }\n', encoding='utf-8', newline='\n')
    module = (Path(__file__).resolve().parents[1] / 'PrebuiltArchive.cmake').as_posix()
    source.joinpath('CMakeLists.txt').write_text(f'''cmake_minimum_required(VERSION 3.25)
project(archive_fixture LANGUAGES C CXX)
include("{module}")
foreach(lib IN LISTS LARECOMP_PREBUILT_LIBRARIES ITEMS larecomp_gpu)
  add_library(${{lib}} STATIC one.cpp two.c)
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
    data = (build / 'larecomp-public.a').read_bytes().lower().replace(b'\\', b'/')
    for path in (root, source, build):
        if os.fsencode(str(path)).lower().replace(b'\\', b'/') in data:
            raise RuntimeError(f'archive contains private path {path}')
    print('PASS: archive bitcode contains no fixture paths')


if __name__ == '__main__':
    main()

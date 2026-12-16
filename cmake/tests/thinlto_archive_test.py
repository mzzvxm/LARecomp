"""Build a small public archive and check its ThinLTO objects for source paths."""

import argparse
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools' / 'prebuilt'))
from checks import check_bitcode_paths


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
  file(MAKE_DIRECTORY "${{CMAKE_CURRENT_SOURCE_DIR}}/${{lib}}")
  set(one "${{CMAKE_CURRENT_SOURCE_DIR}}/${{lib}}/shared.cpp")
  set(two "${{CMAKE_CURRENT_SOURCE_DIR}}/${{lib}}/${{lib}}_two.c")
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
    if not members:
        raise RuntimeError('public archive contains no members')
    check_bitcode_paths(archive, members, args.ar, args.llvm_dis)
    print(f'PASS: disassembled and path-scanned {len(members)} bitcode archive members')

    # The scan must find bitcode strings under arbitrary home and toolchain roots,
    # not only paths known to the fixture's byte-oriented archive scan.
    controls = {
        'home': ('C:/Users/test-user/AppData/Local/LLVM/bin/clang.exe',
                 'const char *path() { return "C:/Users/test-user/AppData/Local/LLVM/bin/clang.exe"; }'),
        'toolchain': ('/home/test-user/larecomp-kit/bin/clang++',
                      'const char *path() { return "/home/test-user/larecomp-kit/bin/clang++"; }'),
    }
    for name, (expected, contents) in controls.items():
        leak_source = source / f'absolute_path_{name}.cpp'
        leak_source.write_text(contents + '\n', encoding='utf-8', newline='\n')
        leak_bitcode = build / f'absolute_path_{name}.bc'
        subprocess.run([args.cxx, '-emit-llvm', '-c', leak_source.name, '-o', str(leak_bitcode)],
                       cwd=source, check=True)
        leak_archive = build / f'absolute_path_{name}.a'
        subprocess.run([args.ar, 'rc', str(leak_archive), str(leak_bitcode)], check=True)
        try:
            check_bitcode_paths(leak_archive, [leak_bitcode.name], args.ar, args.llvm_dis)
        except ValueError as error:
            if expected not in str(error):
                raise
            print(f'PASS: disassembly rejects {name} absolute path ({expected})')
        else:
            raise RuntimeError(f'bitcode disassembly did not reject the {name} absolute path')


if __name__ == '__main__':
    main()

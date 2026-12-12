"""Build a small Ninja target and check staged files without relinking it."""

import argparse
import hashlib
import subprocess
import tempfile
import unittest
from pathlib import Path

MODULE = Path(__file__).resolve().parents[1] / 'InstallManifest.cmake'
GAME_CMAKE = Path(__file__).resolve().parents[2] / 'CMakeLists.txt'
CMAKE = 'cmake'


class StagingTest(unittest.TestCase):
    def run_cmake(self, *args):
        result = subprocess.run([CMAKE, *map(str, args)], capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout + result.stderr

    def test_missing_and_changed_files_without_relink(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / 'source'
            build = root / 'build'
            source.mkdir()
            (source / 'cmake').mkdir()
            for name in ('ReadDeps.cmake', 'ReadXess.cmake', 'deps.json'):
                (source / 'cmake' / name).write_text('', encoding='utf-8')
            (source / 'bin').mkdir()
            for name in ('libxess.dll', 'libxell.dll', 'libxess_fg.dll'):
                (source / 'bin' / name).write_text('runtime one', encoding='utf-8')
            for name in ('LICENSE.txt', 'third-party-programs.txt'):
                (source / name).write_text('notice', encoding='utf-8')
            (source / 'dummy.cpp').write_text('fixture', encoding='utf-8')
            (source / 'runtime.dll').write_text('runtime one', encoding='utf-8')
            (source / 'licence.txt').write_text('licence', encoding='utf-8')
            (source / 'sdk.dll').write_text('sdk module', encoding='utf-8')
            (source / 'vulkan.dylib').write_text('vulkan', encoding='utf-8')
            (source / 'moltenvk.dylib').write_text('moltenvk', encoding='utf-8')
            (source / 'icd.json').write_text('icd', encoding='utf-8')
            (source / 'cmake/VerifyXess.cmake').write_text('''
file(READ "${kit_dir}/bin/libxess.dll" value)
if(NOT value STREQUAL "runtime one" AND NOT value STREQUAL "runtime two")
    message(FATAL_ERROR "kit is corrupt")
endif()
''', encoding='utf-8')
            (source / 'assets').mkdir()
            (source / 'assets' / 'one.txt').write_text('one', encoding='utf-8')
            game_cmake = GAME_CMAKE.read_text(encoding='utf-8')
            verification = game_cmake.split('# Verify the entire set before any of it is copied to the game folder.', 1)[1].split('foreach(pair ', 1)[0]
            (source / 'CMakeLists.txt').write_text(f'''
cmake_minimum_required(VERSION 3.25)
project(StagingFixture NONE)
set(CMAKE_CXX_COMPILE_OBJECT "${{CMAKE_COMMAND}} -E touch <OBJECT>")
set(CMAKE_CXX_LINK_EXECUTABLE "${{CMAKE_COMMAND}} -E touch <TARGET>")
set(CMAKE_CXX_CREATE_SHARED_LIBRARY "${{CMAKE_COMMAND}} -E touch <TARGET>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/runtime")
add_executable(game dummy.cpp)
set_target_properties(game PROPERTIES LINKER_LANGUAGE CXX SUFFIX "")
include("{MODULE.as_posix()}")
add_library(sdk_module SHARED IMPORTED)
set_target_properties(sdk_module PROPERTIES IMPORTED_LOCATION "${{CMAKE_SOURCE_DIR}}/sdk.dll")
add_library(sdk_built SHARED dummy.cpp)
set_target_properties(sdk_built PROPERTIES LINKER_LANGUAGE CXX PREFIX "" SUFFIX ".dll"
    RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/sdk" LIBRARY_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/sdk")
add_custom_command(TARGET game POST_BUILD COMMAND "${{CMAKE_COMMAND}}" -E copy
    "${{CMAKE_SOURCE_DIR}}/sdk.dll" "$<TARGET_FILE:sdk_built>" "${{CMAKE_RUNTIME_OUTPUT_DIRECTORY}}")
function(rexglue_get_runtime_files target out)
    set(${{out}} "$<TARGET_FILE_DIR:${{target}}>/$<TARGET_FILE_NAME:sdk_module>;$<TARGET_FILE_DIR:${{target}}>/$<TARGET_FILE_NAME:sdk_built>" PARENT_SCOPE)
endfunction()
set(APPLE TRUE)
set(REXGLUE_GPU_VULKAN TRUE)
function(_rexglue_stage_macos_vulkan_runtime out target)
    set(${{out}}
        COMMAND "${{CMAKE_COMMAND}}" -E copy_if_different "${{CMAKE_SOURCE_DIR}}/vulkan.dylib" "$<TARGET_FILE_DIR:${{target}}>/vulkan/lib/libvulkan.dylib"
        COMMAND "${{CMAKE_COMMAND}}" -E copy_if_different "${{CMAKE_SOURCE_DIR}}/moltenvk.dylib" "$<TARGET_FILE_DIR:${{target}}>/vulkan/lib/libMoltenVK.dylib"
        COMMAND "${{CMAKE_COMMAND}}" -E copy_if_different "${{CMAKE_SOURCE_DIR}}/icd.json" "$<TARGET_FILE_DIR:${{target}}>/vulkan/icd.json"
        PARENT_SCOPE)
endfunction()
add_custom_command(TARGET game POST_BUILD
    COMMAND "${{CMAKE_COMMAND}}" -E make_directory "${{CMAKE_RUNTIME_OUTPUT_DIRECTORY}}/vulkan/lib"
    COMMAND "${{CMAKE_COMMAND}}" -E copy "${{CMAKE_SOURCE_DIR}}/vulkan.dylib" "${{CMAKE_RUNTIME_OUTPUT_DIRECTORY}}/vulkan/lib/libvulkan.dylib"
    COMMAND "${{CMAKE_COMMAND}}" -E copy "${{CMAKE_SOURCE_DIR}}/moltenvk.dylib" "${{CMAKE_RUNTIME_OUTPUT_DIRECTORY}}/vulkan/lib/libMoltenVK.dylib"
    COMMAND "${{CMAKE_COMMAND}}" -E copy "${{CMAKE_SOURCE_DIR}}/icd.json" "${{CMAKE_RUNTIME_OUTPUT_DIRECTORY}}/vulkan/icd.json")
larecomp_stage_sdk_runtime(game)
set(LARECOMP_XESS_KIT "${{CMAKE_SOURCE_DIR}}")
{verification}
if(COMMAND larecomp_stage_copy)
    set(verify_args VERIFY larecomp_verify_xess)
endif()
if(kit_off)
    larecomp_unstage(game runtime.dll)
else()
    larecomp_stage(game runtime.dll dll SOURCE "${{CMAKE_SOURCE_DIR}}/runtime.dll" ${{verify_args}})
    larecomp_stage(game runtime.dll dll SOURCE "${{CMAKE_SOURCE_DIR}}/runtime.dll" ${{verify_args}})
    if(conflict)
        larecomp_stage(game runtime.dll dll SOURCE "${{CMAKE_SOURCE_DIR}}/licence.txt")
    endif()
endif()
larecomp_stage(game notices/licence.txt licence SOURCE "${{CMAKE_SOURCE_DIR}}/licence.txt")
larecomp_stage(game assets data DIRECTORY SOURCE "${{CMAKE_SOURCE_DIR}}/assets")
''', encoding='utf-8')
            self.run_cmake('-S', source, '-B', build, '-G', 'Ninja')
            self.run_cmake('--build', build, '--target', 'game')
            idle_build = root / 'idle-build'
            self.run_cmake('-S', source, '-B', idle_build, '-G', 'Ninja', '-DCMAKE_SUPPRESS_REGENERATION=ON')
            self.run_cmake('--build', idle_build, '--target', 'game')
            idle = subprocess.run(['ninja', '-C', str(idle_build), '-n', 'game'], capture_output=True, text=True, check=False)
            self.assertEqual(idle.returncode, 0, idle.stdout + idle.stderr)
            self.assertNotIn('VerifyXess.cmake', idle.stdout, 'an unchanged kit must not verify again')
            runtime = build / 'runtime'
            exe = runtime / 'game'
            before = (exe.stat().st_mtime_ns, hashlib.sha256(exe.read_bytes()).hexdigest())
            files = (runtime / 'runtime.dll', runtime / 'notices/licence.txt', runtime / 'assets/one.txt',
                     runtime / 'sdk.dll', runtime / 'sdk_built.dll', runtime / 'vulkan/lib/libvulkan.dylib',
                     runtime / 'vulkan/lib/libMoltenVK.dylib', runtime / 'vulkan/icd.json')
            for path in files:
                path.unlink()
            self.run_cmake('--build', build, '--target', 'game')
            for path in files:
                self.assertTrue(path.is_file(), f'{path} was not restored')
            self.assertEqual(before, (exe.stat().st_mtime_ns, hashlib.sha256(exe.read_bytes()).hexdigest()))
            (source / 'runtime.dll').write_text('runtime two', encoding='utf-8')
            (source / 'bin/libxess.dll').write_text('runtime two', encoding='utf-8')
            (source / 'assets/two.txt').write_text('two', encoding='utf-8')
            self.run_cmake('--build', build, '--target', 'game')
            self.assertEqual((runtime / 'runtime.dll').read_text(encoding='utf-8'), 'runtime two')
            self.assertTrue((runtime / 'assets/two.txt').is_file())
            self.assertEqual(before, (exe.stat().st_mtime_ns, hashlib.sha256(exe.read_bytes()).hexdigest()))
            (source / 'runtime.dll').write_text('corrupt', encoding='utf-8')
            (source / 'bin/libxess.dll').write_text('corrupt', encoding='utf-8')
            (runtime / 'runtime.dll').unlink()
            failed = subprocess.run([CMAKE, '--build', str(build), '--target', 'game'], capture_output=True, text=True, check=False)
            self.assertNotEqual(failed.returncode, 0, failed.stdout + failed.stderr)
            self.assertFalse((runtime / 'runtime.dll').exists(), 'verification must run before the copy')
            conflict = subprocess.run([CMAKE, '-S', str(source), '-B', str(build), '-Dconflict=ON'], capture_output=True, text=True, check=False)
            self.assertNotEqual(conflict.returncode, 0, conflict.stdout + conflict.stderr)
            self.assertIn('Two different inputs', conflict.stdout + conflict.stderr)
            (runtime / 'runtime.dll').write_text('old kit', encoding='utf-8')
            self.run_cmake('-S', source, '-B', build, '-Dkit_off=ON', '-Dconflict=OFF')
            self.run_cmake('--build', build, '--target', 'game')
            self.assertFalse((runtime / 'runtime.dll').exists(), 'disabling the kit must remove its old output')
            self.assertEqual(before, (exe.stat().st_mtime_ns, hashlib.sha256(exe.read_bytes()).hexdigest()))
            self.run_cmake('-S', source, '-B', idle_build, '-Dkit_off=ON', '-Dconflict=OFF')
            self.run_cmake('--build', idle_build, '--target', 'game')
            idle = subprocess.run(['ninja', '-C', str(idle_build), '-n', 'game'], capture_output=True, text=True, check=False)
            self.assertEqual(idle.returncode, 0, idle.stdout + idle.stderr)
            self.assertNotIn(' -E rm ', idle.stdout, 'a disabled kit must not be removed on every build')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--cmake', default='cmake')
    parser.add_argument('--module', type=Path, default=MODULE)
    parser.add_argument('--game-cmake', type=Path, default=GAME_CMAKE)
    args, remaining = parser.parse_known_args()
    CMAKE = args.cmake
    MODULE = args.module.resolve()
    GAME_CMAKE = args.game_cmake.resolve()
    unittest.main(argv=[__file__, *remaining])

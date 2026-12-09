"""Check the build identity written by CMake in Git checkouts and source archives."""

import os
import shutil
import subprocess
import tempfile
from pathlib import Path

GENERATOR = Path(__file__).resolve().parents[1] / 'BuildIdentity.cmake'
ZERO = '0' * 40
OVERRIDE = 'abcdef01' * 5


def run(directory, env, *command, check=True):
    result = subprocess.run(command, cwd=directory, env=env, capture_output=True, text=True, check=False, timeout=30)
    if check:
        assert result.returncode == 0, result.stdout + result.stderr
    return result


def fixture(path):
    path.mkdir()
    (path / 'CMakeLists.txt').write_text(
        'cmake_minimum_required(VERSION 3.25)\nproject(BuildIdentityFixture NONE)\n'
        f'include("{GENERATOR.as_posix()}")\n'
        'larecomp_generate_build_identity("${CMAKE_CURRENT_BINARY_DIR}/identity.h")\n', encoding='utf-8')


def expect(result, header, commit, source, *, channel='DEV', dirty='', version='0,0,0,0'):
    identity = f'{channel} - {commit[:8]}{dirty} - 1970-01-01'
    text = header.read_text(encoding='utf-8')
    assert f'#define LARECOMP_BUILD_ID "{identity}"' in text, text
    assert f'#define LARECOMP_BUILD_COMMIT_FULL "{commit}"' in text, text
    assert f'#define LARECOMP_BUILD_FILE_VERSION {version}\n' in text, text
    lines = [line for line in result.stdout.splitlines() if line.startswith('-- Build identity:')]
    assert len(lines) == 1 and identity in lines[0] and source in lines[0], result.stdout + result.stderr
    print(lines[0])


def main():
    cmake = shutil.which('cmake')
    ninja = shutil.which('ninja')
    assert cmake and ninja, 'CMake and Ninja are needed for the configure fixture'
    env = dict(os.environ, SOURCE_DATE_EPOCH='0', GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull)
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        archive, checkout, broken = (root / name for name in ('archive', 'checkout', 'broken'))
        for source in (archive, checkout, broken):
            fixture(source)

        def configure(name, source, *options, environment=env, check=True):
            build = root / name
            result = run(root, environment, cmake, '-G', 'Ninja', '-S', str(source), '-B', str(build),
                         f'-DCMAKE_MAKE_PROGRAM={ninja}', *options, check=check)
            return result, build / 'identity.h'

        expect(*configure('archive-build', archive), ZERO, 'no Git checkout')
        expect(*configure('override', archive, '-DLARECOMP_BUILD_CHANNEL=PREVIEW', f'-DLARECOMP_BUILD_COMMIT={OVERRIDE.upper()}'),
               OVERRIDE, 'configured archive commit', channel='PREVIEW')
        expect(*configure('release', archive, '-DLARECOMP_RELEASE_VERSION=1.2.3'), ZERO, 'no Git checkout',
               channel='v1.2.3', version='1,2,3,0')
        expect(*configure('large-release', archive, '-DLARECOMP_RELEASE_VERSION=65536.2.3'), ZERO, 'no Git checkout',
               channel='v65536.2.3')
        for number, option in enumerate(('BUILD_CHANNEL=preview', 'RELEASE_VERSION=v1.2.3', 'BUILD_COMMIT=abcdef01')):
            result, _ = configure(f'invalid-{number}', archive, f'-DLARECOMP_{option}', check=False)
            assert result.returncode != 0, option

        (broken / '.git').write_text('gitdir: missing-git-directory\n', encoding='utf-8')
        expect(*configure('broken-build', broken), ZERO, 'Git HEAD unavailable')
        expect(*configure('broken-override', broken, f'-DLARECOMP_BUILD_COMMIT={OVERRIDE}'),
               OVERRIDE, 'configured archive commit')

        run(checkout, env, 'git', 'init', '--quiet')
        run(checkout, env, 'git', 'add', 'CMakeLists.txt')
        commit_args = ('git', '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid', 'commit')
        run(checkout, env, *commit_args, '-m', 'Fixture')
        commit = run(checkout, env, 'git', 'rev-parse', 'HEAD').stdout.strip()

        missing_path = root / 'empty-path'
        missing_path.mkdir()
        without_git = dict(env, PATH=str(missing_path), LOCALAPPDATA=str(missing_path))
        expect(*configure('missing-git', checkout, '-DCMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF',
                          '-DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF', environment=without_git),
               ZERO, 'Git executable unavailable')

        refused = dict(env, GIT_TEST_ASSUME_DIFFERENT_OWNER='1')
        ownership = run(checkout, refused, 'git', 'rev-parse', 'HEAD', check=False)
        assert ownership.returncode != 0 and 'dubious ownership' in ownership.stderr, ownership.stderr
        expect(*configure('wrong-owner', checkout, environment=refused), ZERO, 'dubious ownership')

        run(checkout, env, 'git', 'config', 'core.bare', 'true')
        expect(*configure('no-worktree', checkout), ZERO, 'Git status unavailable')
        run(checkout, env, 'git', 'config', 'core.bare', 'false')

        result, header = configure('checkout-build', checkout, f'-DLARECOMP_BUILD_COMMIT={OVERRIDE}')
        expect(result, header, commit, 'Git HEAD')
        run(checkout, env, *commit_args, '--allow-empty', '-m', 'Advance HEAD')
        commit = run(checkout, env, 'git', 'rev-parse', 'HEAD').stdout.strip()
        expect(run(root, env, cmake, '--build', str(header.parent)), header, commit, 'Git HEAD')

        # A shallow boundary and detached HEAD both leave this commit readable.
        (checkout / '.git/shallow').write_text(commit + '\n', encoding='utf-8')
        assert run(checkout, env, 'git', 'rev-parse', '--is-shallow-repository').stdout.strip() == 'true'
        expect(*configure('shallow', checkout), commit, 'Git HEAD')
        run(checkout, env, 'git', 'checkout', '--quiet', '--detach')
        expect(*configure('shallow-detached', checkout), commit, 'Git HEAD')
        (checkout / 'edit.txt').touch()
        expect(*configure('shallow-detached', checkout), commit, 'Git HEAD', dirty='+dirty')

        script_header = root / 'script-identity.h'
        result = run(checkout, env, cmake, f'-DLARECOMP_BUILD_ID_OUTPUT={script_header}', '-P', str(GENERATOR))
        expect(result, script_header, commit, 'Git HEAD', dirty='+dirty')
    print('Build identity checks passed')


if __name__ == '__main__':
    main()
